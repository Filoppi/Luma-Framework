#define GAME_UNREAL_ENGINE 1

#define LUMA_PATCH_BYTECODE_SYNC 1
#define LUMA_PATCH_SYNC_MODE_CLONE DEVELOPMENT
#define ENABLE_POST_DRAW_DISPATCH_CALLBACK 1
#define GEOMETRY_SHADER_SUPPORT 1
#define CHECK_GRAPHICS_API_COMPATIBILITY 1
#define ENABLE_DYNAMIC_SHADER_REGISTRATION 1

#include "..\..\Core\core.hpp"
#include "includes\shader_detect.hpp"
#include "includes\engine_version.hpp"
#include "includes\combine_lut.h"
#include "includes\tonemap.h"
#include "includes\camera_hook.hpp"
#include "includes\game_speed_hook.hpp"
#include "includes\console_variables.hpp"
#include "includes\console_variable_editor.hpp"
#include "includes\render_target_pool.hpp"
#include "includes\high_dpi.hpp"

#include <bit>

namespace
{
   UE::EngineVersion engine_version; // Cached per process; value is e.g. 427, or 0 when unknown.
   UE::EngineVersion post_process_engine_version; // The version the post process shaders match, it can differ from "engine_version" if the game mixed them
   UE::GameInfo game_info = UE::generic_game_info; // Detected game for edge cases. Needs to be set before shaders compilation.

   // These are filled up at runtime. Note that shader creation can overlap draws on the RHI thread.
   ShaderHashesList shader_hashes_TAA;
   ShaderHashesList shader_hashes_TAA_Candidates;
   ShaderHashesList shader_hashes_SSAO;      // Added SSAO list
   ShaderHashesList shader_hashes_Dithering; // Dithering shader list
   ShaderHashesList shader_hashes_tonemap_candidates;
   ShaderHashesList shader_hashes_combined_lut_candidates;

   GlobalCBInfo global_cb_info;

   // Combined LUT permutations registration, cached from boot, to register the layout shifts found in the game's shaders later on
   UE::CombineLUT::CallType combined_lut_call_type = UE::CombineLUT::CallType::Luma;
   std::atomic<bool> combined_lut_permutations_pending = false; // New permutations were registered after boot, and need compiling
   bool custom_combined_lut_layout = false; // From the game definitions, skips checking the combined LUT parameters against the stock layout
   UE::CombineLUT::Upgrades combined_lut_upgrades = UE::CombineLUT::Upgrades::None; // Boot state, the requested ones the engine version supports
   bool HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades upgrade) { return UE::CombineLUT::HasUpgrade(combined_lut_upgrades, upgrade); }
   uint32_t upgraded_combined_lut_size = UE::CombineLUT::OriginalLUTSize; // The size of the LUTs we created ourselves
   bool lut_size_cvar_found = false; // Whether "r.LUT.Size" could be set to "upgraded_combined_lut_size", otherwise the game's LUTs are assumed to stay at the default size

   std::unordered_map<uint32_t, UE::Tonemap::Permutation> tonemap_shader_permutations;
   std::unordered_map<uint32_t, UE::CombineLUT::Permutation> combined_lut_permutations; // Original hash to permutation data

   std::shared_mutex ssao_mutex;      // Added mutex for SSAO info
   std::shared_mutex dithering_mutex; // Mutex for dithering info
   std::unordered_map<uint64_t, TAAShaderInfo> taa_shader_candidate_info;
   std::unordered_map<uint64_t, SSAOShaderInfo> ssao_shader_info_map;           // Added map for SSAO info
   std::unordered_map<uint64_t, DitheringShaderInfo> dithering_shader_info_map; // Map for dithering info

   // User settings
   namespace
   {
      bool enable_dithering_fix = false; // Master switch for dithering fix
      bool sr_auto_exposure = true;
      bool fsr_zero_velocity_factor = false; // FSR 3 only

      bool first_boot = true; // Automatic setting
      bool hdr_enabled = true; // Runtime state
      bool enable_hdr = hdr_enabled; // Boot state
      bool next_boot_enable_hdr = enable_hdr; // The value we serialize, that will be ignored until reboot
      bool force_original_combined_lut_shaders = false;
      std::atomic<bool> dump_tonemap_shaders;
      bool use_legacy_hdr = false;
      bool auto_rebuild_combined_lut = false;

      CB::LumaGameSettings cb_default_game_settings;
   } // namespace

   // UE consts
   constexpr UINT legacy_grading_lut_size = 16; // Before 4.8, it was grading only. This was fixed.
   constexpr UINT default_combined_lut_size = 32; // From 4.8 to 5.1 it was fixed to 32x32x32 in shaders, even if variable in code. Since 5.3 it's fully variable

   // Luma settings
   constexpr UINT luma_combined_lut_upgrade_thread_size = 8; // Note: this might be 4 too in 3D textures, but 8 also works for our custom shaders
   constexpr bool inline_combined_lut_upgrade = false; // Whether to upgrade the LUT inline in place of the original draw call, or to delay it, so we only do it when needed. This can accidentally make other render target LUTs upgraded to HDR too, and get parameters stuck until the game draws the LUT again, but it's slightly faster.
   PUBLISHING_CONSTEXPR bool direct_combined_lut_upgrade = false; // In case "inline_combined_lut_upgrade" is false, this makes the LUTs Luma custom shader re-draw directly on their original texture. Disabled by default as it risks polluting it if HDR is then disabled, and giving us less control on the size. This might prevent our higher bit depth (and FLOAT range) replacement LUTs from being taken advantage of. Doesn't always work with "force_combined_lut_compute_shader_upgrade" as PS permutations aren't registered.
   constexpr bool force_combined_lut_compute_shader_upgrade = true; // Potentially improves performance and anyway avoids us from having to test both the pixel and compute versions of LUT shaders
   constexpr UE::CombineLUT::Upgrades requested_combined_lut_upgrades = UE::CombineLUT::Upgrades::All; // Note: clean the shaders cache if you change these because they are not part of the shader permutation key
   constexpr bool remove_post_tonemap_output_clamps = true; // All post process materials do a max(0, color.rgb) at the end, including the ones that draw after tonemapping. By patching that instruction our, we can preserve scRGB colors without clamping to SDR gamut.

   constexpr char early_ue4_log_recipe[] = "PS/UE4_EarlyLogFix.recipe.yml";
   constexpr char post_tonemap_output_clamp_recipe[] = "PS/UE_PostTonemapOutputClamp.recipe.yml";
   constexpr char highlights_softening_recipe[] = "PS/UE_HighlightsSoftening.recipe.yml";
   constexpr uint32_t ENABLE_HIGHLIGHTS_SOFTENING_HASH = char_ptr_crc32("ENABLE_HIGHLIGHTS_SOFTENING");

#if LUMA_USE_DXP
   // Loads one of this game's recipes ("Recipes" folder), they are read once and reused (executing them is thread safe)
   std::shared_ptr<const dxp::sm5::Recipe> LoadGameRecipe(const char* identity)
   {
      const auto path = shaders_path / Globals::GAME_NAME / "Recipes" / identity;
      auto parsed = dxp::sm5::Recipe::ParseFromFile(path.string());
      if (!parsed)
      {
         reshade::log::message(reshade::log::level::error, std::format("UE: Failed to load the recipe \"{}\": {}", path.string(), parsed.error()).c_str());
         return nullptr;
      }
      return std::make_shared<const dxp::sm5::Recipe>(std::move(*parsed));
   }
#endif

   // UE 4.8-4.15 encoded the LUT input in pure log, clipping everything below its 0 (~0.0027 linear), 4.16 added an offset to fix it.
   // This patches the stock LUT decoder and its fullscreen consumers (tonemappers) to do the same, through the DXP recipe,
   // and returns the patched bytecode (without the container), or nullptr if nothing was patched.
   // Luma's own LUT builders receive "LUMA_UE_FIX_EARLY_LOG" instead, both need to be paired, so this is decided at boot.
   // Replaces the vector immediates that have the same value in their xyz (or yzw) lanes and 0 in the other one, e.g. "l(14.0, 14.0, 14.0, 0.0)".
   // Returns how many were replaced.
   size_t ReplaceImmediateTriples(std::byte* code, size_t size, float from, float to)
   {
      size_t count = 0;
      const size_t dwords = size / sizeof(float);
      const auto get = [code](size_t i) { float value; std::memcpy(&value, code + i * sizeof(float), sizeof(float)); return value; };
      for (size_t i = 0; i + 4 <= dwords; ++i)
      {
         const float a = get(i), b = get(i + 1), c = get(i + 2), d = get(i + 3);
         size_t first;
         if (a == from && b == from && c == from && d == 0.f) first = i;
         else if (a == 0.f && b == from && c == from && d == from) first = i + 1;
         else continue;
         for (size_t j = 0; j < 3; ++j)
            std::memcpy(code + (first + j) * sizeof(float), &to, sizeof(float));
         ++count;
         i += 3;
      }
      return count;
   }

   // The linear value the LUT input log encoding maps 0 to, for a given stops range (~0.00267 at 14)
   float GetLogZero(float log_range = UE::CombineLUT::OriginalLogRange) { return std::exp2((-444.f / 1023.f) * log_range) * 0.18f; }

   // Changes the stops range of the LUT input log encoding (from the vanilla 14) in the tonemappers ("encoder") or in the game's LUT builders ("decoder").
   // Expects the early log fix to already have been applied to it (if it was going to be). Returns false if nothing matched.
   bool PatchCombinedLUTLogRange(std::byte* code, size_t size, float log_range, bool encoder)
   {
      // The vanilla immediates exactly as the shader compiler folded them (they'd likely not match if computed here)
      constexpr float original_range = UE::CombineLUT::OriginalLogRange;
      constexpr float original_inverse_range = 0.071428575f; // 1 / 14
      constexpr float original_encode_offset = 0.6107269525527954f; // -log2(0.18) / 14 + 444 / 1023
      constexpr float original_decode_offset = -6.07624626159668f; // -444 / 1023 * 14
      constexpr float original_zero = 0.002667719265446067f;
      constexpr float original_normalized_zero = 0.014820662327110767f; // "original_zero" / 0.18
      const float zero = GetLogZero(log_range);
      if (encoder)
      {
         // "log2(x) / range - log2(0.18) / range + 444 / 1023" (4.11+), or "log2(x / 0.18) / range + 444 / 1023" (4.8-4.10, whose offset doesn't depend on the range).
         // The black offset (added to "x" before the log) is in the same space as "x".
         const size_t scales = ReplaceImmediateTriples(code, size, original_inverse_range, 1.f / log_range);
         ReplaceImmediateTriples(code, size, original_encode_offset, -std::log2(0.18f) / log_range + 444.f / 1023.f);
         ReplaceImmediateTriples(code, size, original_zero, zero);
         ReplaceImmediateTriples(code, size, original_normalized_zero, zero / 0.18f);
         return scales != 0;
      }
      // "exp2((x - 444 / 1023) * range) * 0.18 - zero", with the subtraction and multiplication either split or fused
      size_t scales = ReplaceImmediateTriples(code, size, original_range, log_range);
      scales += ReplaceImmediateTriples(code, size, original_decode_offset, (-444.f / 1023.f) * log_range);
      ReplaceImmediateTriples(code, size, -original_zero, -zero);
      return scales != 0;
   }

   // Runs the DXP recipes on a combined LUT ("tonemapper" false) or on a tonemapper ("tonemapper" true), in order, each on the output of the previous one.
   // Returns the patched bytecode (without the container), or nullptr if nothing was patched.
   std::unique_ptr<std::byte[]> PatchTonemapRecipes(size_t& size, const std::byte* shader_container, size_t shader_container_size, bool tonemapper)
   {
#if LUMA_USE_DXP
      if (!shader_container || shader_container_size == 0)
         return nullptr;

      std::vector<uint8_t> patched_container;
      const auto execute = [&](const std::shared_ptr<const dxp::sm5::Recipe>& recipe, const char* description)
      {
         if (!recipe)
            return;
         const std::span<const uint8_t> input = patched_container.empty() ? std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(shader_container), shader_container_size) : std::span<const uint8_t>(patched_container);
         auto report = recipe->Execute(input);
         if (!report)
         {
            reshade::log::message(reshade::log::level::warning, std::format("UE: {} recipe failed: {}", description, report.error()).c_str());
            return;
         }
         if (report->modified && !report->output_bytes.empty())
            patched_container = std::move(report->output_bytes);
      };

      if (HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::FixEarlyLog))
      {
         static const std::shared_ptr<const dxp::sm5::Recipe> recipe = LoadGameRecipe(early_ue4_log_recipe);
         execute(recipe, "Early log LUT fix");
      }
      // Defined on boot.
      if (tonemapper && GetShaderDefineData(ENABLE_HIGHLIGHTS_SOFTENING_HASH).editable_data.GetNumericalValue() != 0)
      {
         static const std::shared_ptr<const dxp::sm5::Recipe> recipe = LoadGameRecipe(highlights_softening_recipe);
         execute(recipe, "Highlights softening");
      }
      if (patched_container.empty())
         return nullptr;

      const Patch::ByteCodeView view = Patch::FindShaderByteCode(patched_container.data(), patched_container.size());
      if (!view.valid)
         return nullptr;
      auto new_code = std::make_unique<std::byte[]>(view.bytecode_size);
      std::memcpy(new_code.get(), view.bytecode, view.bytecode_size);
      size = view.bytecode_size;
      return new_code;
#else
      return nullptr;
#endif
   }

   // Up to 4.7 the combined LUT is an SDR LUT mixer that is sampled by the per pixel tonemapper, so we simply replace it in place, writing to its upgraded texture.
   bool ShouldInlineCombinedLUTUpgrade() { return inline_combined_lut_upgrade || UE::CombineLUT::IsGradingOnlyLegacyVersion(post_process_engine_version.value); }

   static inline bool NearZero(float v, float eps)
   {
      return std::fabs(v) <= eps;
   }

   // Row-major projection shape check; falls back to transpose if needed
   static inline bool MatrixLikeProjection(const Math::Matrix44F& m, float eps = 1e-3f)
   {
      // Rows 0–1 off-diagonals ~ 0
      if (!NearZero(m.m01, eps) || !NearZero(m.m02, eps) || !NearZero(m.m03, eps))
         return false;
      if (!NearZero(m.m10, eps) || !NearZero(m.m12, eps) || !NearZero(m.m13, eps))
         return false;

      // Perspective term and last row
      if (std::fabs(m.m23) < 0.95f)
         return false; // m23 ≈ ±1
      if (!NearZero(m.m30, eps) || !NearZero(m.m31, eps) || !NearZero(m.m33, eps))
         return false;

      // Depth terms (normal/reversed/infinite)
      if (NearZero(m.m22, eps) && NearZero(m.m32, eps))
         return false;

      return true;
   }

   static inline bool ProjectionHasJitter(const Math::Matrix44F& m, float2 max_jitter, float eps = 1e-3f)
   {
      if ((m.m20 == 0.0f && m.m21 == 0.0f) || std::fabs(m.m20) > max_jitter.x || std::fabs(m.m21) > max_jitter.y)
      {
         return false;
      }
      return true;
   }

   static inline bool IsViewSizeInvSize(const float4& v, float aspect_ratio, float eps = 1e-3f)
   {
      if (v.x > 32.0f && v.y > 32.0f &&
          v.z > 0.f && v.w > 0.f)
      {
         const float inv_w = 1.0f / v.x;
         const float inv_h = 1.0f / v.y;
         if (std::fabs(v.z - inv_w) < FLT_EPSILON &&
             std::fabs(v.w - inv_h) < FLT_EPSILON)
         {
            if (std::fabs((v.x / v.y) - aspect_ratio) < eps)
            {
               return true;
            }
         }
      }
      return false;
   }

   static inline float ComputeNearPlane(const Math::Matrix44F& view_to_clip)
   {
      return (view_to_clip.m33 - view_to_clip.m32) / (view_to_clip.m22 - view_to_clip.m23);
   }

   static inline float ComputeFovY(const Math::Matrix44F& view_to_clip)
   {
      float eps = 1e-3f;
      if (!NearZero(view_to_clip.m11, eps))
      {
         return atan(1.f / view_to_clip.m11) * 2.0;
      }
      return 0.0f;
   }
} // namespace

struct CombinedLUTData
{
   UE::CombineLUT::Permutation permutation;

   DrawStateStack<DrawStateStackType::Compute> compute_state_stack;
   DrawStateStack<DrawStateStackType::ExtendedGraphics> graphics_state_stack;

   com_ptr<ID3D11PixelShader> original_ps;
   com_ptr<ID3D11ComputeShader> original_cs;

   com_ptr<ID3D11Resource> upgraded_lut_texture; // 2D or 3D
   com_ptr<ID3D11ShaderResourceView> upgraded_lut_texture_srv;
   com_ptr<ID3D11UnorderedAccessView> upgraded_lut_texture_uav;
   com_ptr<ID3D11RenderTargetView> upgraded_lut_texture_rtv;

   bool pending_rebuild = true; // As of UE5.8, this is actually a global flag (there's only one cached lut at any given time, if any changes, all of them are re-rendered)

   bool is_main_scene = false; // Set to true once this LUT texture has been identified as being used for the main tonemap/scene, as opposed to separate render targets. Only valid for the frame.
   com_ptr<ID3D11Resource> tonemapper_texture; // What tonemap/encode/grade shader output texture is this LUT used with?
   std::vector<com_ptr<ID3D11Resource>> post_process_textures; // The chain of post process textures used by post process effects (materials) that run after tonemapping. Each might create their own target texture.
};

struct GameDeviceDataUnrealEngine final : public GameDeviceData
{
#if ENABLE_SR
   // SR
   com_ptr<ID3D11Texture2D> sr_motion_vectors;
   com_ptr<ID3D11Resource> sr_source_color;
   com_ptr<ID3D11Resource> depth_buffer;
   com_ptr<ID3D11RenderTargetView> sr_motion_vectors_rtv;
   com_ptr<ID3D11UnorderedAccessView> sr_motion_vectors_uav;
   std::unique_ptr<SR::SettingsData> sr_settings_data;
   std::unique_ptr<SR::SuperResolutionImpl::DrawData> sr_draw_data;
   std::atomic<bool> found_per_view_globals = false;
   std::atomic<bool> camera_cut = false;
   std::atomic<bool> drew_taa = false;
   // What SR drew this frame, re-used by other TAA passes of the same view (same source color)
   com_ptr<ID3D11Resource> sr_drawn_source;
   com_ptr<ID3D11Texture2D> sr_drawn_output; // The TAA output or "sr_output_color"
   uint2 sr_drawn_size = {};
#endif // ENABLE_SR
   float4 render_resolution = {0.0f, 0.0f, 0.0f, 0.0f};
   float4 viewport_rect = {0.0f, 0.0f, 0.0f, 0.0f};
   float2 jitter = {0.0f, 0.0f};
   float near_plane = 0.01f;
   float far_plane = FLT_MAX;
   float fov_y = 60.0f;
   Matrix44F view_to_clip_matrix;
   Matrix44F clip_to_prev_clip_matrix;

   // HDR
   recursive_shared_mutex combined_luts_mutex; // Needs to be recursive as we might get destruction callbacks (within e.g. Draw/Dispatch DX11 calls) that lock this while it was already locked
   std::unordered_map<ID3D11Resource*, CombinedLUTData> combined_luts; // Original LUT to Upgraded combined LUT, and all its data. Resources are pooled in UE so the data can actually change (e.g. a different permutation)
   bool combined_lut_texture_is_3d = true; // Since UE 4.0 combined LUTs are always volume, the 3D decision is based on HW support, and is always true on Windows
   bool combined_lut_uses_compute = false; // Config bases before 5.7 (defaulted false), after that it's always compute
   std::atomic<bool> upgraded_combined_lut_active = false;
   std::atomic<bool> upgraded_tonemap_active = false;
   std::atomic<bool> drew_tonemapper = false; // Have we already drawn the tonemapper (final encode call) this frame?
   uint combined_lut_size = default_combined_lut_size; // The size of the LUTs that Unreal creates/uses
};

class UnrealEngine final : public Game
{
   static GameDeviceDataUnrealEngine& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<GameDeviceDataUnrealEngine*>(device_data.game);
   }

#if ENABLE_SR
   // The area of the TAA output texture that is written to (in its top left corner), or zero if SR can't draw it (TAA then runs natively).
   // UE's render target pool can give TAA a texture bigger than the view (e.g. Scarlet Nexus during combat hits), so the texture size isn't necessarily the SR output size.
   static uint2 GetSROutputSize(ID3D11DeviceContext* native_device_context, const GameDeviceDataUnrealEngine& game_device_data, bool is_compute_shader, const TAAShaderInfo& taa_shader_info, const D3D11_TEXTURE2D_DESC& output_desc)
   {
      const uint2 output_size = {output_desc.Width, output_desc.Height};
      const uint2 render_size = {UINT(std::lrintf(game_device_data.render_resolution.x)), UINT(std::lrintf(game_device_data.render_resolution.y))};
      if (!is_compute_shader)
      {
         // Pixel shader TAA: the viewport is the output area (SR only writes from the top left corner)
         D3D11_VIEWPORT viewport;
         UINT num_viewports = 1;
         native_device_context->RSGetViewports(&num_viewports, &viewport);
         if (num_viewports == 0)
            return output_size;
         if (viewport.TopLeftX != 0.f || viewport.TopLeftY != 0.f || viewport.Width < 1.f || viewport.Height < 1.f)
            return {};
         const uint2 viewport_size = {(std::min)(UINT(std::lrintf(viewport.Width)), output_size.x), (std::min)(UINT(std::lrintf(viewport.Height)), output_size.y)};
         if (render_size.x > viewport_size.x || render_size.y > viewport_size.y)
            return {};
         return viewport_size;
      }

      // Compute shader TAA: there's no viewport. If the output is bigger than the render resolution, but has the same size as the (pooled) source color texture, it's a 1:1 pass in a bigger texture, not an upscale.
      if (taa_shader_info.source_texture_register < 0 || render_size.x == 0 || render_size.y == 0 || render_size.x > output_size.x || render_size.y > output_size.y || render_size == output_size)
         return output_size;
      com_ptr<ID3D11ShaderResourceView> source_color_srv;
      native_device_context->CSGetShaderResources(taa_shader_info.source_texture_register, 1, &source_color_srv);
      com_ptr<ID3D11Resource> source_color;
      if (source_color_srv)
         source_color_srv->GetResource(&source_color);
      com_ptr<ID3D11Texture2D> source_color_texture;
      if (!source_color || FAILED(source_color->QueryInterface(&source_color_texture)))
         return output_size;
      D3D11_TEXTURE2D_DESC source_color_desc;
      source_color_texture->GetDesc(&source_color_desc);
      return (source_color_desc.Width == output_size.x && source_color_desc.Height == output_size.y) ? render_size : output_size;
   }

   // Copies the SR output area into the TAA output texture (the rest of it is left untouched)
   static void CopySROutput(ID3D11DeviceContext* native_device_context, ID3D11Texture2D* target, ID3D11Texture2D* source, uint2 size)
   {
      if (target != source)
      {
         const D3D11_BOX box = {0, 0, 0, size.x, size.y, 1};
         native_device_context->CopySubresourceRegion(target, 0, 0, 0, 0, source, 0, &box);
      }
   }
#endif // ENABLE_SR

   static void DecodeMotionVectorsPS(ID3D11DeviceContext* native_device_context, DeviceData& device_data, TAAShaderInfo& taa_shader_info)
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      com_ptr<ID3D11ShaderResourceView> depth_texture_srv;
      com_ptr<ID3D11ShaderResourceView> mv_texture_srv;
      com_ptr<ID3D11Buffer> global_cbuffer;

      if (taa_shader_info.depth_texture_register != 0)
      {
         native_device_context->PSGetShaderResources(taa_shader_info.depth_texture_register, 1, &depth_texture_srv);
         ID3D11ShaderResourceView* const depth_srv = depth_texture_srv.get();
         native_device_context->PSSetShaderResources(0, 1, &depth_srv);
      }
      if (taa_shader_info.velocity_texture_register != 1)
      {
         native_device_context->PSGetShaderResources(taa_shader_info.velocity_texture_register, 1, &mv_texture_srv);
         ID3D11ShaderResourceView* const motion_vector_srv = mv_texture_srv.get();
         native_device_context->PSSetShaderResources(1, 1, &motion_vector_srv);
      }
      if (taa_shader_info.global_buffer_register_index != 1)
      {
         native_device_context->PSGetConstantBuffers(taa_shader_info.global_buffer_register_index, 1, &global_cbuffer);
         ID3D11Buffer* const cb1 = global_cbuffer.get();
         native_device_context->PSSetConstantBuffers(1, 1, &cb1);
      }
      ID3D11RenderTargetView* const dlss_motion_vectors_rtv_const = game_device_data.sr_motion_vectors_rtv.get();

      native_device_context->VSSetShader(device_data.native_vertex_shaders[CompileTimeStringHash("Copy VS")].get(), nullptr, 0);
      native_device_context->PSSetShader(device_data.native_pixel_shaders[CompileTimeStringHash("Decode MVs PS")].get(), nullptr, 0);
      native_device_context->CSSetShader(nullptr, nullptr, 0);
      native_device_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      ID3D11SamplerState* const sampler_state_point = device_data.sampler_state_point.get();
      native_device_context->PSSetSamplers(0, 1, &sampler_state_point);
      native_device_context->OMSetRenderTargets(1, &dlss_motion_vectors_rtv_const, nullptr);
      native_device_context->Draw(4, 0);
      Trace::CustomDraw(native_device_context, "SR Decode Motion Vectors", 4);
   }

   static void DecodeMotionVectorsCS(ID3D11DeviceContext* context, DeviceData& device_data, TAAShaderInfo& taa_shader_info)
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      com_ptr<ID3D11Buffer> global_cbuffer;

      if (taa_shader_info.depth_texture_register != 0)
      {
         ID3D11ShaderResourceView* depth_srv;
         context->CSGetShaderResources(taa_shader_info.depth_texture_register, 1, &depth_srv);
         context->CSSetShaderResources(0, 1, &depth_srv);
      }
      if (taa_shader_info.velocity_texture_register != 1)
      {
         ID3D11ShaderResourceView* motion_vector_srv;
         context->CSGetShaderResources(taa_shader_info.velocity_texture_register, 1, &motion_vector_srv);
         context->CSSetShaderResources(1, 1, &motion_vector_srv);
      }
      if (taa_shader_info.global_buffer_register_index != 1)
      {
         context->CSGetConstantBuffers(taa_shader_info.global_buffer_register_index, 1, &global_cbuffer);
         ID3D11Buffer* const cb1 = global_cbuffer.get();
         context->CSSetConstantBuffers(1, 1, &cb1);
      }
      ID3D11UnorderedAccessView* const dlss_motion_vectors_uav_const = game_device_data.sr_motion_vectors_uav.get();

      context->VSSetShader(nullptr, nullptr, 0);
      context->PSSetShader(nullptr, nullptr, 0); // TODO: delete these? not needed
      context->CSSetShader(device_data.native_compute_shaders[CompileTimeStringHash("Decode MVs CS")].get(), nullptr, 0);
      context->CSSetUnorderedAccessViews(0, 1, &dlss_motion_vectors_uav_const, nullptr);
      UINT width = static_cast<UINT>(game_device_data.render_resolution.x);
      UINT height = static_cast<UINT>(game_device_data.render_resolution.y);
      UINT groupsX = (width + 8 - 1) / 8;
      UINT groupsY = (height + 8 - 1) / 8;
      context->Dispatch(groupsX, groupsY, 1);
      Trace::CustomDispatch(context, "SR Decode Motion Vectors", groupsX, groupsY, 1);
   }

   static void DecodeMotionVectors(bool is_compute_shader, ID3D11DeviceContext* context, DeviceData& device_data, TAAShaderInfo& taa_shader_info)
   {
      if (is_compute_shader)
         DecodeMotionVectorsCS(context, device_data, taa_shader_info);
      else
         DecodeMotionVectorsPS(context, device_data, taa_shader_info);
   }

public:
   void OnLoad(std::filesystem::path& file_path, bool failed) override
   {
      if (!failed)
      {
         reshade::register_event<reshade::addon_event::map_buffer_region>(UnrealEngine::OnMapBufferRegion);
         reshade::register_event<reshade::addon_event::unmap_buffer_region>(UnrealEngine::OnUnmapBufferRegion);
         reshade::register_event<reshade::addon_event::destroy_resource>(UnrealEngine::OnDestroyResource);
      }
   }
   void OnInit(bool async) override
   {
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('0');

#if DEVELOPMENT
      // Scene rendering is linear until the tonemapper
      default_display_encoding = DisplayEncodingType::Linear;
#endif

      bool force_dump_tonemap_shaders = false;
      if (reshade::get_config_value(nullptr, NAME, "DumpTonemapShaders", force_dump_tonemap_shaders))
         dump_tonemap_shaders = force_dump_tonemap_shaders;

      // Identify the game before registering or compiling its shader permutations, as in the Unity mod.
      // The user can force the mod to behave like a specific game, otherwise it's identified by the executable
      uint32_t forced_game_id = UE::GAME_UNREAL_ENGINE_GENERIC;
      reshade::get_config_value(nullptr, NAME, "GameID", forced_game_id);
      game_info = UE::DetectGame(System::GetModulePath(), forced_game_id);
      custom_combined_lut_layout = game_info.custom_combined_lut_layout;
      sub_game_shader_define = game_info.shader_define;
      reshade::log::message(reshade::log::level::info, std::format("UE: Game {} (ID {})", game_info.title, uint32_t(game_info.id)).c_str());

      // Add per game shader hashes that require texture format upgrades, after tonemapping:
      if (enable_hdr && game_info.id == UE::GAME_LITTLE_NIGHTMARES_ENHANCED)
      {
         auto_texture_format_upgrade_shader_hashes.try_emplace(0x9A6F4220, std::vector<uint8_t>{}, std::vector<uint8_t>{0}); // Little Nightmares Enhanced Edition - FSR Sharpening/Upscaling - it changes the aspect ratio and resolution at the same time and thus fails aspect ratio checks
      }

      engine_version = UE::DetectEngineVersion();
      post_process_engine_version = engine_version;
      // What Remains of Edith Finch's custom pool destroys and recreates render targets every frame when over a low hardcoded budget (e.g. at high resolutions)
      if (game_info.id == UE::GAME_WHAT_REMAINS_OF_EDITH_FINCH)
         UE::RenderTargetPool::DisableGSOverBudgetFreeing();
      if (game_info.post_process_engine_version_override != 0)
      {
         reshade::log::message(reshade::log::level::info, std::format("UE: Overriding post process engine version {} with {} for this game.", engine_version.value, game_info.post_process_engine_version_override).c_str());
         post_process_engine_version.major = game_info.post_process_engine_version_override / 100;
         post_process_engine_version.minor = game_info.post_process_engine_version_override % 100;
         post_process_engine_version.patch = 0;
         post_process_engine_version.value = game_info.post_process_engine_version_override;
         post_process_engine_version.source = UE::EngineVersionSource::GameOverride;
      }
      const bool is_ue3 = post_process_engine_version.major == 3;

      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue(enable_hdr && !is_ue3 ? '0' : '1'); // Unreal Engine 4+ games almost always encode with sRGB, not gamma 2.2. UE3 was gamma 2.2 // TODO: expose a user setting for this, or auto detect it from shader branches (though the selection happens at runtime)
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1');

      // "OnInit()" runs every time the addon is (re)loaded, so don't add the define again (not sure why they don't get cleared)
      const bool has_legacy_hdr_tonemap_type_define = std::any_of(shader_defines_data.begin(), shader_defines_data.end(), [](const ShaderDefineData& data) { return std::strcmp(data.default_data.GetName(), "LEGACY_HDR_TONEMAP_TYPE") == 0; });
      if (enable_hdr && !has_legacy_hdr_tonemap_type_define)
      {
         std::vector<ShaderDefineData> game_shader_defines_data = {
            {"ENABLE_LUMA", '1', true, false, "Non Legacy HDR only: Allow disabling the mod's improvements to the game's look", 1},
            {"LEGACY_HDR_TONEMAP_TYPE", '2', true, false, "Legacy UE4+ HDR only:\n0 - Vanilla SDR\n1 - Pumbo AdvancedAutoHDR\n2 - Luma HDR (Vanilla+) (Suggested)\n3 - Raw/Untonemapped", 3},
            {"ENABLE_HIGHLIGHTS_SOFTENING", '1', true, false, "Fixes visible steps around strong lights that burn through bloom. It will soften the scene highlights before adding bloom to smooth it all (e.g. light bulbs, neons, particles).\nThis problem never appeared in SDR as it'd clip before you could see it.\nOn UE 4.8+, changing this requires a restart.", 1},
         };
         shader_defines_data.append_range(game_shader_defines_data);
      }

      native_shaders_definitions.emplace(CompileTimeStringHash("Decode MVs PS"), ShaderDefinition{"Luma_MotionVec_UE4_Decode", reshade::api::pipeline_subobject_type::pixel_shader});
      native_shaders_definitions.emplace(CompileTimeStringHash("Decode MVs CS"), ShaderDefinition{"Luma_MotionVec_UE4_Decode", reshade::api::pipeline_subobject_type::compute_shader});
      luma_settings_cbuffer_index = 9;
      luma_data_cbuffer_index = 8;

      if (enable_hdr)
      {
         native_shaders_definitions.emplace(CompileTimeStringHash("Upgrade Tonemap LUT 3D"), ShaderDefinition{"Luma_UpgradeTonemapLUT", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"DIMENSIONS_3D", "1"}}});
         native_shaders_definitions.emplace(CompileTimeStringHash("Upgrade Tonemap LUT 2D"), ShaderDefinition{"Luma_UpgradeTonemapLUT", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"DIMENSIONS_2D", "1"}}});
      }

      // This registers all valid LUT permutations for the found engine version,
      // we don't try to predict the shader hash the game will use, but we simply pre-compile all known permutations, so we can later match them with the game's ones.
      if (post_process_engine_version.IsKnown())
      {
         reshade::log::message(reshade::log::level::info, std::format("UE: Engine {}.{}.{} ({}), source: {}", engine_version.major, engine_version.minor, engine_version.patch, engine_version.value, UE::EngineVersionSourceName(engine_version.source)).c_str());

         if (enable_hdr)
         {
            // Before UE 4.8, tonemapping and encoding were done per pixel, not through a combined LUT, which would have instead been used for grading only.
            if (UE::Tonemap::Permutation{post_process_engine_version.value}.IsLegacyUE4() || is_ue3)
            {
               UE::Tonemap::RegisterPermutations(native_shaders_definitions, post_process_engine_version.value, reshade::api::pipeline_subobject_type::pixel_shader);
               // The SDR LUT mixer it samples, replaced in place to write to the upgraded texture
               UE::CombineLUT::RegisterPermutations(native_shaders_definitions, post_process_engine_version.value, reshade::api::pipeline_subobject_type::pixel_shader, reshade::api::pipeline_subobject_type::compute_shader, UE::CombineLUT::DefaultDimensions, UE::CombineLUT::CallType::Original);
            }
            else
            {
               // Pick the requested LUT upgrades the engine version supports
               {
                  UE::CombineLUT::Upgrades supported_upgrades = UE::CombineLUT::Upgrades::None;
                  if (LUMA_USE_DXP && post_process_engine_version.value <= 415) // The LUT decoders and their consumers are patched through DXP (see "PatchTonemapRecipes()")
                     supported_upgrades = supported_upgrades | UE::CombineLUT::Upgrades::FixEarlyLog;
                  // Increasing the LUT size (precision) is always supported because we
                  // both override the engine "r.LUT.Size" cvar for the LUT size (available from 4.8), and up to (including) 5.1,
                  // we also patch the shaders hardcoded LUT size of 32x in the original tonemapper and combined lut shaders,
                  // so we are always good (unless some game modified this stuff).
                  supported_upgrades = supported_upgrades | UE::CombineLUT::Upgrades::ImprovePrecision;
                  // Since 5.8 these are variable
                  if (post_process_engine_version.value <= 507)
                     supported_upgrades = supported_upgrades | UE::CombineLUT::Upgrades::FixOutputScale | UE::CombineLUT::Upgrades::ExtendLogRange; // TODO: we can't we extend the log range in 5.8+?

                  combined_lut_upgrades = supported_upgrades & requested_combined_lut_upgrades;
                  // Set the upgraded LUT size cvar on boot (its location depends on the engine code, not on the post process shaders version).
                  lut_size_cvar_found = HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::ImprovePrecision) && UE::ConsoleVariables::SetLUTSize(engine_version.value, UE::CombineLUT::GetLUTSize(combined_lut_upgrades));
                  if (HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::ImprovePrecision) && !lut_size_cvar_found)
                  {
                     // The game would keep allocating LUTs of the original size, which the patched shaders wouldn't match:
                     // up to 5.1 the LUT builder and the tonemapper hardcode the size (both get patched), and from 5.2 they read it from the game's LUT texture.
                     // The cvar should always be found, so this needs fixing in its detection for this game.
                     combined_lut_upgrades = UE::CombineLUT::Upgrades(uint32_t(combined_lut_upgrades) & ~uint32_t(UE::CombineLUT::Upgrades::ImprovePrecision));
                     reshade::log::message(reshade::log::level::error, "UE: \"r.LUT.Size\" could not be found, the combined LUT precision upgrade is disabled.");
                  }
                  upgraded_combined_lut_size = UE::CombineLUT::GetLUTSize(combined_lut_upgrades);

                  reshade::log::message(reshade::log::level::info, std::format("UE: Combined LUT upgrades 0x{:X}, size {}, log range {}", uint32_t(combined_lut_upgrades), upgraded_combined_lut_size, UE::CombineLUT::GetLogRange(combined_lut_upgrades)).c_str());

                  // Legacy HDR upgrades the game's LUTs, so it needs to know what the patched tonemappers expect
                  for (const uint32_t key : {CompileTimeStringHash("Upgrade Tonemap LUT 3D"), CompileTimeStringHash("Upgrade Tonemap LUT 2D")})
                  {
                     const auto definition = native_shaders_definitions.find(key);
                     if (definition == native_shaders_definitions.end()) continue;
                     auto& defines = definition->second.defines_data;
                     // "OnInit()" can run more than once on the same definitions, so replace the previous values instead of appending them again
                     const auto set_define = [&defines](const char* name, std::string value)
                     {
                        for (auto& define : defines)
                        {
                           if (define.name == name)
                           {
                              define.value = std::move(value);
                              return;
                           }
                        }
                        defines.push_back({name, std::move(value)});
                     };
                     set_define("LUMA_UE_FIX_LUT_OUTPUT_SCALE", HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::FixOutputScale) ? "1" : "0");
                     set_define("LUMA_UE_LUT_LOG_ZERO_OFFSET", (post_process_engine_version.value >= 416 || HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::FixEarlyLog)) ? "1" : "0");
                     set_define("LUMA_UE_LOG_RANGE", std::to_string(UE::CombineLUT::GetLogRange(combined_lut_upgrades)));
                     if (HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::ImprovePrecision))
                        set_define("LUT_SIZE", std::to_string(upgraded_combined_lut_size)); // Input LUT size
                     set_define("LUMA_UE_TARGET_LUT_SIZE", std::to_string(upgraded_combined_lut_size)); // Output LUT size
                  }
               }

               combined_lut_call_type = inline_combined_lut_upgrade ? UE::CombineLUT::CallType::Original : (force_combined_lut_compute_shader_upgrade ? UE::CombineLUT::CallType::LumaForceCompute : UE::CombineLUT::CallType::Luma);
               UE::CombineLUT::RegisterPermutations(native_shaders_definitions, post_process_engine_version.value, reshade::api::pipeline_subobject_type::pixel_shader, reshade::api::pipeline_subobject_type::compute_shader, UE::CombineLUT::DefaultDimensions, combined_lut_call_type, combined_lut_upgrades);
            }
         }
      }
      else
      {
         reshade::log::message(reshade::log::level::info, "UE: Engine version could not be determined.");

         // This will only work from UE 4.8 but other methods might work anyway
         use_legacy_hdr = true;
         cb_default_game_settings.HDRHighlightsHuePreservation = 0.4f;
         cb_default_game_settings.HDRHighlightsChrominancePreservation = 0.2f;
      }
   }

#if LUMA_HAS_RECIPE_PROVIDERS
   void OnInitDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      dxp::PatchOptions options;
      options.SetEnv("enabled", false);
      Patch::SetOptions(device_data, CompileTimeStringHash(early_ue4_log_recipe), std::move(options));
      dxp::PatchOptions post_tonemap_options;
      post_tonemap_options.SetEnv("enabled", remove_post_tonemap_output_clamps && enable_hdr); // Filter conditions here as this one is applied globally, not manually
      Patch::SetOptions(device_data, CompileTimeStringHash(post_tonemap_output_clamp_recipe), std::move(post_tonemap_options));
      dxp::PatchOptions highlights_softening_options;
      highlights_softening_options.SetEnv("enabled", false);
      Patch::SetOptions(device_data, CompileTimeStringHash(highlights_softening_recipe), std::move(highlights_softening_options));
   }
#endif

   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      // Shadows of the Damned clamps the viewport size before the first present.
      if (engine_version.major == 3 && game_info.id == UE::GAME_SHADOWS_OF_THE_DAMNED)
         UE::CameraHook::Update(engine_version, game_info.id);

      device_data.game = new GameDeviceDataUnrealEngine;
      auto& game_device_data = GetGameDeviceData(device_data);

      game_device_data.view_to_clip_matrix.SetIdentity();
      game_device_data.clip_to_prev_clip_matrix.SetIdentity();

      game_device_data.combined_lut_size = lut_size_cvar_found ? upgraded_combined_lut_size : default_combined_lut_size;
   }

   void OnInitSwapchain(reshade::api::swapchain* swapchain) override
   {
      auto& device_data = *swapchain->get_device()->get_private_data<DeviceData>();
      auto& game_device_data = GetGameDeviceData(device_data);

      // Start from here, we then update it later in case the game rendered with black bars due to forcing a different aspect ratio from the swapchain buffer
      game_device_data.render_resolution = {device_data.render_resolution.x, device_data.render_resolution.y, 1.0f / device_data.render_resolution.x, 1.0f / device_data.render_resolution.y};
      game_device_data.viewport_rect = {0.0f, 0.0f, device_data.render_resolution.x, device_data.render_resolution.y};

      UE::HighDPI::OnInitSwapchain(static_cast<HWND>(swapchain->get_hwnd()));
   }

   std::unique_ptr<std::byte[]> PatchShaderBytecodeSync(const std::byte* code, size_t& size, reshade::api::pipeline_subobject_type type, uint64_t shader_hash = -1, const std::byte* shader_object = nullptr, size_t shader_object_size = 0) override
   {
      // Only process pixel/compute shaders
      if (type != reshade::api::pipeline_subobject_type::pixel_shader && type != reshade::api::pipeline_subobject_type::compute_shader)
         return nullptr;

      // Dump the raw CSOs before making any modifications to them. We do this in "DEVELOPMENT" too for consistency.
      const auto DumpTonemapShader = [&](const char* name)
      {
         const std::lock_guard lock(s_mutex_dumping);
         static std::unordered_map<std::string, std::vector<std::byte>> pending;

         // Cache all shaders that pass through here so we could dump them later. There's only ~10 tonemapper+LUT permutations so this shouldn't make stutters worse.
         pending.try_emplace(std::format("{}_0x{:08X}.cso", name, uint32_t(shader_hash)), shader_object, shader_object + shader_object_size);

         if (!dump_tonemap_shaders)
            return;

         const auto path = shaders_path / Globals::GAME_NAME / "TonemapDump";
         std::error_code ec;
         std::filesystem::create_directories(path, ec);
         for (const auto& [filename, bytes] : pending)
         {
            std::ofstream file(path / filename, std::ios::binary);
            if (!file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()))
               reshade::log::message(reshade::log::level::warning, ("UE: Failed to dump " + filename).c_str());
         }
         pending.clear();
      };

      // UE3 and UE4 (<= 4.7) combined grading LUT detection:
      if (enable_hdr && type == reshade::api::pipeline_subobject_type::pixel_shader && UE::Tonemap::Permutation::IsSupportedVersion(post_process_engine_version.value))
      {
         if (const auto shader_permutation = UE::Tonemap::DeterminePermutationFromBytecode(post_process_engine_version.value, code, size, game_info.id))
         {
            {
               const std::shared_lock lock(s_mutex_shader_objects);
               ASSERT(native_shaders_definitions.contains(shader_permutation->Key()));
            }
            std::unique_lock lock(s_mutex_shader_registration);
            tonemap_shader_permutations.insert_or_assign(uint32_t(shader_hash), *shader_permutation);
            auto_texture_format_upgrade_shader_hashes.try_emplace(uint32_t(shader_hash), std::vector<uint8_t>{0}, std::vector<uint8_t>{});

            const char* shader_name = shader_permutation->IsUE3() ? "UE3 Grade/Tonemap/Encode" : (shader_permutation->IsLegacyUE4() ? "Legacy UE4 Grade/Tonemap/Encode" : "UE4/UE5 Grade/Tonemap/Encode");
#if DEVELOPMENT
            forced_shader_names.emplace(uint32_t(shader_hash), shader_name);
#endif
            lock.unlock();

            // Only dump the legacy tonemappers here, we dump the 4.8+ ones elsewhere.
            DumpTonemapShader("Tonemap");
            reshade::log::message(reshade::log::level::info, std::format("UE: {} 0x{:08X}", shader_name, shader_hash).c_str());

            return nullptr;
         }
      }

      // UE3 combined grading LUT detection:
      if (enable_hdr && type == reshade::api::pipeline_subobject_type::pixel_shader && post_process_engine_version.major == 3)
      {
         const auto ue3 = UE::CombineLUT::DetectUE3PostProcess(code, size, game_info.id);
         if (ue3.pass == UE::CombineLUT::UE3PostProcessPass::LUTBuilder)
         {
            DumpTonemapShader("LUT");
            reshade::log::message(reshade::log::level::info, std::format("UE3: LUT builder 0x{:08X}, game {}, LUMA_UE_LUT_COUNT={}", shader_hash, game_info.shader_define, ue3.lut_count).c_str());

            const UE::CombineLUT::Permutation permutation{post_process_engine_version.value, ue3.lut_count, UE::CombineLUT::Dimensions::Unwrapped2D};
            {
               const std::shared_lock lock(s_mutex_shader_objects);
               ASSERT(native_shaders_definitions.contains(permutation.Key()));
            }
            const std::unique_lock lock(s_mutex_shader_registration);
            combined_lut_permutations.insert_or_assign(uint32_t(shader_hash), permutation);
            shader_hashes_combined_lut_candidates.pixel_shaders.emplace(uint32_t(shader_hash));
            // Upgrade UE3 LUTs too, to minimize quantization
            auto_texture_format_upgrade_shader_hashes.try_emplace(uint32_t(shader_hash), std::vector<uint8_t>{0}, std::vector<uint8_t>{});
#if DEVELOPMENT
            forced_shader_names.emplace(uint32_t(shader_hash), "UE3 Color Grading LUT");
#endif
            return nullptr;
         }
         // Note: this partially overlaps with "UE::Tonemap::DeterminePermutationFromBytecode" from above but helps register cases that failed that detection. We won't replace their shader.
         // TODO: delay this until the bottom where we also apply some patches to fix BT.601 luminance?
         else if (ue3.pass == UE::CombineLUT::UE3PostProcessPass::Tonemap)
         {
            DumpTonemapShader("Tonemap");
            if (ue3.generic_tonemap_layout)
               reshade::log::message(reshade::log::level::info, std::format("UE3: Tonemapper 0x{:08X}, UE3_TONEMAP_MODE={}, UE3_NOISE={}, UE3_TRANSLUCENCY={}", shader_hash, ue3.tone_mode, int(ue3.grain), int(ue3.translucency)).c_str());
            else
               reshade::log::message(reshade::log::level::info, std::format("UE3: Tonemapper 0x{:08X} uses a different layout from the generic replacement.", shader_hash).c_str());

            const std::unique_lock lock(s_mutex_shader_registration);
            auto_texture_format_upgrade_shader_hashes.try_emplace(uint32_t(shader_hash), std::vector<uint8_t>{0}, std::vector<uint8_t>{});
#if DEVELOPMENT
            forced_shader_names.emplace(uint32_t(shader_hash), "UE3 Grade/Tonemap/Encode");
#endif
            return nullptr;
         }
      }

      // Tonemap and Tonemap LUT Detection
      // UE always (~) has this matrix in the tonemap LUT.
      // We also reliably find sRGB encoding and decoding coeffs, ACES matrices, BT.601 luminance coeffs etc.
      //
      // This pattern isn't present in older UE4 versions, and also it's not necessarily saved in the same order as here.
      constexpr std::array<float, 9> aces_blue_correct_matrix = {
         0.9404372683f, -0.0183068787f, 0.0778696104f,
         0.0083786969f, 0.8286599939f, 0.1629613092f,
         0.0005471261f, -0.0008833746f, 1.0003362486f};
      // x /= 1.05
      const std::vector<uint8_t> pattern_lut_output_scaling_a = {0x3E, 0xCF, 0x73, 0x3F, 0x3E, 0xCF, 0x73, 0x3F, 0x3E, 0xCF, 0x73, 0x3F};
      const std::vector<uint8_t> pattern_lut_output_scaling_b = {0x3D, 0xCF, 0x73, 0x3F, 0x3D, 0xCF, 0x73, 0x3F, 0x3D, 0xCF, 0x73, 0x3F};
      // sRGB identifier (1.055 etc)
      const std::vector<uint8_t> pattern_srgb = {0x3D, 0x0A, 0x87, 0x3F, 0x3D, 0x0A, 0x87, 0x3F, 0x3D, 0x0A, 0x87, 0x3F};
      // "6.10352e-5" from "x = max(6.10352e-5, x)" in the sRGB encode/decode conversions
      const std::vector<uint8_t> pattern_srgb_conversion_max = {0x06, 0x00, 0x80, 0x38, 0x06, 0x00, 0x80, 0x38, 0x06, 0x00, 0x80, 0x38};
      // float3(0.299, 0.587, 0.114)
      const std::vector<std::byte> pattern_bt_601_luminance_vector_a = {
         std::byte{0x87}, std::byte{0x16}, std::byte{0x99}, std::byte{0x3E},
         std::byte{0xA2}, std::byte{0x45}, std::byte{0x16}, std::byte{0x3F},
         std::byte{0xD5}, std::byte{0x78}, std::byte{0xE9}, std::byte{0x3D}};
      // float3(0.3, 0.59, 0.11)
      const std::vector<uint8_t> pattern_bt_601_luminance_vector_b = {0x9A, 0x99, 0x99, 0x3E, 0x3D, 0x0A, 0x17, 0x3F, 0xAE, 0x47, 0xE1, 0x3D};
      const std::vector<std::byte> pattern_bt_709_luminance_vector = {
         std::byte{0xD0}, std::byte{0xB3}, std::byte{0x59}, std::byte{0x3E},
         std::byte{0x59}, std::byte{0x17}, std::byte{0x37}, std::byte{0x3F},
         std::byte{0x98}, std::byte{0xDD}, std::byte{0x93}, std::byte{0x3D}};
      const std::vector<uint8_t> pattern_zero = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

      const bool modern_lut = post_process_engine_version.value >= 508;
      const bool grading_only_legacy_lut = UE::CombineLUT::IsGradingOnlyLegacyVersion(post_process_engine_version.value);
      const auto stage = type == reshade::api::pipeline_subobject_type::compute_shader ? UE::CombineLUT::Stage::Compute : UE::CombineLUT::Stage::Pixel;

      std::optional<UE::CombineLUT::Permutation> combined_lut_shader_permutation = std::nullopt;
      bool found_combined_lut = false;
      bool found_modified_combined_lut_layout = false;
      if (enable_hdr && post_process_engine_version.IsKnown())
      {
         if (modern_lut || grading_only_legacy_lut)
         {
            // UE 5.8+ always uses compute for combined LUTs. The legacy LUT mixer has no distinctive literals, so its interface and parameters layout identify it.
            if ((modern_lut && stage == UE::CombineLUT::Stage::Compute) || (grading_only_legacy_lut && stage == UE::CombineLUT::Stage::Pixel))
            {
               combined_lut_shader_permutation = UE::CombineLUT::DeterminePermutationFromBytecode(post_process_engine_version.value, stage, code, size, false);
               found_combined_lut = combined_lut_shader_permutation.has_value();
               // Scan again to check if the layout was modified!
               if (!custom_combined_lut_layout)
                  combined_lut_shader_permutation = UE::CombineLUT::DeterminePermutationFromBytecode(post_process_engine_version.value, stage, code, size, !custom_combined_lut_layout, &found_modified_combined_lut_layout);
            }
         }
         // For in between UE4-5 versions, scan for these patterns.
         else
         {
            found_combined_lut = (!System::ScanMemoryForPattern(code, size, pattern_lut_output_scaling_a, false, sizeof(uint32_t)).empty() || !System::ScanMemoryForPattern(code, size, pattern_lut_output_scaling_b, false, sizeof(uint32_t)).empty()) && !System::ScanMemoryForPattern(code, size, pattern_srgb, false, sizeof(uint32_t)).empty();
            if (found_combined_lut)
            {
               combined_lut_shader_permutation = UE::CombineLUT::DeterminePermutationFromBytecode(post_process_engine_version.value, stage, code, size, !custom_combined_lut_layout, &found_modified_combined_lut_layout, game_info.id);
            }
         }
      }

      // Cache the permutation for the game's shader hash.
      if (found_combined_lut)
      {
         if (found_modified_combined_lut_layout)
         {
            reshade::log::message(reshade::log::level::warning, std::format("UE: Combined LUT 0x{:08X} has parameters added among the stock ones, the game modified it.", uint32_t(shader_hash)).c_str());
            // Warn once, without blocking the thread creating the shader
            static std::atomic<bool> warned_modified_layout = false;
            if (!warned_modified_layout.exchange(true))
            {
               dump_tonemap_shaders = true; // Start dumping from now on.
               std::thread([]()
               {
                  MessageBoxA(NULL, "This game's tonemapping/grading/encoding combined LUT shader seems to not match with its identified vanilla Unreal Engine version.\nLuma will fall back to its Legacy HDR for it.\n\nAfter closing the game, please send the .cso files in \"Luma\\Unreal Engine\\TonemapDump\" to the Luma developers.", NAME, MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
               }).detach();
            }
         }

         DumpTonemapShader(found_modified_combined_lut_layout ? "CustomLUT" : "LUT");

         bool registered = false;
         if (combined_lut_shader_permutation)
         {
            combined_lut_shader_permutation->call_type = ShouldInlineCombinedLUTUpgrade() ? UE::CombineLUT::CallType::Original : UE::CombineLUT::CallType::Luma;
            if (!ShouldInlineCombinedLUTUpgrade() && force_combined_lut_compute_shader_upgrade && stage == UE::CombineLUT::Stage::Pixel)
            {
               // Skip adding the custom pixel shader permutations, exclusively add the "compute from pixel" ones
               combined_lut_shader_permutation->call_type = UE::CombineLUT::CallType::LumaForceCompute;
               combined_lut_shader_permutation->stage = UE::CombineLUT::Stage::Compute;
            }

            {
               const std::shared_lock lock(s_mutex_shader_objects);
               // We likely already declared this predicted permutation on boot. It's not like the game would have duplicate permutations (though it's possible if they unload shader objects)
               registered = native_shaders_definitions.contains(combined_lut_shader_permutation->Key());
            }
            if (!registered && combined_lut_shader_permutation->leading_registers != 0)
            {
               // The game declared extra parameters before the stock ones (e.g. in common shader includes), so register the permutations for this layout shift,
               // they will be compiled on the next present. Until then, the LUT falls back to Legacy HDR.
               {
                  const std::unique_lock lock(s_mutex_shader_objects);
                  UE::CombineLUT::RegisterPermutations(native_shaders_definitions, post_process_engine_version.value, reshade::api::pipeline_subobject_type::pixel_shader, reshade::api::pipeline_subobject_type::compute_shader, UE::CombineLUT::DefaultDimensions, combined_lut_call_type, combined_lut_upgrades, combined_lut_shader_permutation->leading_registers);
                  registered = native_shaders_definitions.contains(combined_lut_shader_permutation->Key());
               }
               if (registered)
               {
                  combined_lut_permutations_pending = true;
                  reshade::log::message(reshade::log::level::info, std::format("UE: Combined LUT 0x{:08X} has {} leading cbuffer registers, registering their permutations.", uint32_t(shader_hash), combined_lut_shader_permutation->leading_registers).c_str());
               }
            }
            if (registered)
            {
               reshade::log::message(reshade::log::level::info, std::format("UE: Combined LUT 0x{:08X} (version {}, {} grading LUTs, {} leading registers, {})", uint32_t(shader_hash), combined_lut_shader_permutation->version, combined_lut_shader_permutation->grading_luts, combined_lut_shader_permutation->leading_registers, combined_lut_shader_permutation->stage == UE::CombineLUT::Stage::Compute ? "compute" : "pixel").c_str());
            }
            else
            {
               reshade::log::message(reshade::log::level::warning, std::format("UE: Combined LUT 0x{:08X} permutation failed to register.", uint32_t(shader_hash)).c_str());
            }
         }

         std::unique_lock shader_lock(s_mutex_shader_registration);
         if (registered)
            combined_lut_permutations.insert_or_assign(uint32_t(shader_hash), *combined_lut_shader_permutation);
         if (type == reshade::api::pipeline_subobject_type::pixel_shader)
         {
            shader_hashes_combined_lut_candidates.pixel_shaders.emplace(uint32_t(shader_hash));
         }
         else
         {
            shader_hashes_combined_lut_candidates.compute_shaders.emplace(uint32_t(shader_hash));
         }
         // Only upgrade original combined LUT format if we are not making an upgraded copy of their texture. This could also result into NaNs in certain engine versions (unless we used a UNORM format or we fixed them before at the end of a custom shader)
         if (ShouldInlineCombinedLUTUpgrade())
         {
            // Automatically upgrade these!!!
            auto_texture_format_upgrade_shader_hashes.try_emplace(
               uint32_t(shader_hash),
               type == reshade::api::pipeline_subobject_type::pixel_shader ? std::vector<uint8_t>{0} : std::vector<uint8_t>{},
               type == reshade::api::pipeline_subobject_type::pixel_shader ? std::vector<uint8_t>{} : std::vector<uint8_t>{0});
         }

#if DEVELOPMENT
         forced_shader_names.emplace(uint32_t(shader_hash), grading_only_legacy_lut ? "Legacy UE4 Color Grading LUT" : "Combined Grade/Tonemap/Encode LUT");
#endif
         shader_lock.unlock();

         if (grading_only_legacy_lut)
         {
            return nullptr;
         }

         // Fix the early UE4 log LUT encoding first (it adds instructions), the in-place patches below then run on its output
         std::unique_ptr<std::byte[]> new_code = PatchTonemapRecipes(size, shader_object, shader_object_size, false);
         const std::byte* source_code = new_code ? new_code.get() : code;

         // Don't divide the LUT output by 1.05, the tonemappers were patched to not multiply it back.
         // Luma replaces these LUTs anyway, but the original ones might still be used in some cases (e.g. if the replacement failed).
         if (HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::FixOutputScale))
         {
            bool patched_lut_scale = false;
            for (const auto* pattern : {&pattern_lut_output_scaling_a, &pattern_lut_output_scaling_b})
            {
               for (std::byte* match : System::ScanMemoryForPattern(source_code, size, *pattern, false, sizeof(uint32_t)))
               {
                  if (!new_code)
                  {
                     new_code = std::make_unique<std::byte[]>(size);
                     std::memcpy(new_code.get(), code, size);
                  }
                  const size_t offset = match - source_code;
                  constexpr float one = 1.f;
                  for (size_t i = 0; i < pattern->size(); i += sizeof(float))
                     std::memcpy(new_code.get() + offset + i, &one, sizeof(float));
                  patched_lut_scale = true;
               }
            }
            if (!patched_lut_scale)
               reshade::log::message(reshade::log::level::warning, std::format("UE: Combined LUT 0x{:08X} doesn't scale its output in the expected way, it will be too dark if Luma doesn't replace it.", uint32_t(shader_hash)).c_str());
         }

         // Decode the LUT input with the same log range the tonemappers were patched to
         if (HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::ExtendLogRange))
         {
            if (!new_code)
            {
               new_code = std::make_unique<std::byte[]>(size);
               std::memcpy(new_code.get(), code, size);
               source_code = new_code.get();
            }
            if (!PatchCombinedLUTLogRange(new_code.get(), size, UE::CombineLUT::GetLogRange(combined_lut_upgrades), false))
               reshade::log::message(reshade::log::level::warning, std::format("UE: Combined LUT 0x{:08X} doesn't decode its input in the expected way, its colors will be wrong if Luma doesn't replace it.", uint32_t(shader_hash)).c_str());
         }

         // Fix the LUTs hardcoding a size of 32x independently of r.LUT.Size before 5.2, making them match our targeted size upgrades.
         if (upgraded_combined_lut_size != default_combined_lut_size &&
             !UE::CombineLUT::IsShaderLUTSizeVariable(post_process_engine_version.value) &&
             // The pixel and compute shaders share the same neutral color math. 2D LUTs use different math, which isn't patched (they were never used on DX11/12).
             (!combined_lut_shader_permutation || combined_lut_shader_permutation->dimensions == UE::CombineLUT::Dimensions::Volume3D))
         {
#if 1 // Walk the decoded DXBC instructions for the slice mul and UV mad.
            constexpr float last_slice = float(default_combined_lut_size - 1);
            constexpr float original_uv_scale = float(default_combined_lut_size) / last_slice;
            constexpr float original_uv_bias = -0.5f / last_slice;
            constexpr std::array slice_literal{1.f / last_slice};
            constexpr std::array scale_literal{original_uv_scale, original_uv_scale, 0.f, 0.f};
            constexpr std::array bias_literal{original_uv_bias, original_uv_bias, 0.f, 0.f};

            auto word = [&](size_t index)
            {
               uint32_t value;
               std::memcpy(&value, source_code + index * sizeof(value), sizeof(value));
               return value;
            };
            // The PQ (HDR output devices) branch doesn't fold its math into a mad: "add uv, -0.5/32" then "mul uv, 32/31". Optional, as only the newer versions have it.
            constexpr std::array separate_bias_literal{-0.5f / float(default_combined_lut_size), -0.5f / float(default_combined_lut_size), 0.f, 0.f};
            size_t separate_scale_offset = 0, separate_bias_offset = 0;
            bool separate_valid = true;
            size_t slice_offset = 0, scale_offset = 0, bias_offset = 0;
            bool valid = size % sizeof(uint32_t) == 0;
            for (size_t i = 0, words = size / sizeof(uint32_t); valid && i < words;)
            {
               const uint32_t token = word(i);
               const auto opcode = DECODE_D3D10_SB_OPCODE_TYPE(token);
               const bool custom_data = opcode == D3D10_SB_OPCODE_CUSTOMDATA;
               const size_t length = custom_data ? (i + 1 < words ? word(i + 1) : 0) : DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(token);
               if (length < (custom_data ? 2u : 1u) || length > words - i)
               {
                  valid = false;
                  break;
               }
               size_t operand_index = i + 1;
               const size_t end = i + length;
               i = end;
               if ((opcode != D3D10_SB_OPCODE_MUL && opcode != D3D10_SB_OPCODE_MAD && opcode != D3D10_SB_OPCODE_ADD) || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(token))
                  continue;

               auto read_register = [&](bool destination)
               {
                  if (operand_index == end)
                     return false;
                  const uint32_t operand = word(operand_index);
                  const auto type = DECODE_D3D10_SB_OPERAND_TYPE(operand);
                  if ((type != D3D10_SB_OPERAND_TYPE_TEMP && (destination || type != D3D10_SB_OPERAND_TYPE_INPUT)) ||
                      DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(operand) != D3D10_SB_OPERAND_INDEX_1D ||
                      DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, operand) != D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
                     return false;

                  size_t index = operand_index + 1;
                  for (uint32_t token = operand; index < end && DECODE_IS_D3D10_SB_OPERAND_EXTENDED(token);)
                     token = word(index++);
                  if (index == end)
                     return false;
                  operand_index = index + 1; // Skip the register index.
                  return true;
               };
               auto read_immediate = [&](std::span<const float> values) -> size_t
               {
                  if (end - operand_index <= values.size())
                     return 0;
                  const uint32_t operand = word(operand_index);
                  const auto components = values.size() == 1 ? D3D10_SB_OPERAND_1_COMPONENT : D3D10_SB_OPERAND_4_COMPONENT;
                  if (DECODE_D3D10_SB_OPERAND_TYPE(operand) != D3D10_SB_OPERAND_TYPE_IMMEDIATE32 ||
                      DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(operand) != components ||
                      DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(operand) != D3D10_SB_OPERAND_INDEX_0D ||
                      DECODE_IS_D3D10_SB_OPERAND_EXTENDED(operand))
                     return 0;

                  const size_t value_index = operand_index + 1;
                  for (size_t j = 0; j < values.size(); ++j)
                     if (word(value_index + j) != std::bit_cast<uint32_t>(values[j]))
                        return 0;
                  operand_index = value_index + values.size();
                  return value_index * sizeof(uint32_t);
               };
               if (!read_register(true))
                  continue;

               if (opcode == D3D10_SB_OPCODE_ADD)
               {
                  const size_t bias = read_register(false) ? read_immediate(separate_bias_literal) : 0;
                  if (bias && operand_index == end)
                  {
                     separate_valid &= separate_bias_offset == 0;
                     separate_bias_offset = bias;
                  }
               }
               else if (opcode == D3D10_SB_OPCODE_MUL)
               {
                  size_t slice = 0;
                  if (read_register(false))
                  {
                     slice = read_immediate(slice_literal);
                     if (!slice)
                     {
                        const size_t scale = read_immediate(scale_literal);
                        if (scale && operand_index == end)
                        {
                           separate_valid &= separate_scale_offset == 0;
                           separate_scale_offset = scale;
                        }
                        continue;
                     }
                  }
                  else
                  {
                     slice = read_immediate(slice_literal);
                     if (!slice || !read_register(false))
                        continue;
                  }
                  if (slice && operand_index == end)
                  {
                     valid = slice_offset == 0;
                     slice_offset = slice;
                  }
               }
               else if (read_register(false))
               {
                  const size_t scale = read_immediate(scale_literal);
                  const size_t bias = scale ? read_immediate(bias_literal) : 0;
                  if (bias && operand_index == end)
                  {
                     valid = scale_offset == 0;
                     scale_offset = scale;
                     bias_offset = bias;
                  }
               }
            }

            // Require one match for each instruction before modifying either.
            if (valid && slice_offset && scale_offset)
            {
               if (!new_code)
               {
                  new_code = std::make_unique<std::byte[]>(size);
                  std::memcpy(new_code.get(), code, size);
                  source_code = new_code.get();
               }

               const float inv_last_slice = 1.f / float(upgraded_combined_lut_size - 1);
               const float uv_scale = float(upgraded_combined_lut_size) / float(upgraded_combined_lut_size - 1);
               const float uv_bias = -0.5f / float(upgraded_combined_lut_size - 1);
               const std::array scales{uv_scale, uv_scale};
               const std::array biases{uv_bias, uv_bias};
               std::memcpy(new_code.get() + slice_offset, &inv_last_slice, sizeof(float));
               std::memcpy(new_code.get() + scale_offset, scales.data(), sizeof(scales));
               std::memcpy(new_code.get() + bias_offset, biases.data(), sizeof(biases));

               // "(uv - 0.5/size) * size/(size-1)" in the PQ branch
               if (separate_valid && separate_scale_offset && separate_bias_offset)
               {
                  const float separate_bias = -0.5f / float(upgraded_combined_lut_size);
                  const std::array separate_biases{separate_bias, separate_bias};
                  std::memcpy(new_code.get() + separate_scale_offset, scales.data(), sizeof(scales));
                  std::memcpy(new_code.get() + separate_bias_offset, separate_biases.data(), sizeof(separate_biases));
               }
               else if (separate_scale_offset || separate_bias_offset)
               {
                  reshade::log::message(reshade::log::level::warning, std::format("UE: Combined LUT 0x{:08X} PQ branch coordinates could not be patched for size {}.", uint32_t(shader_hash), upgraded_combined_lut_size).c_str());
               }
            }
            else
            {
               reshade::log::message(reshade::log::level::warning, std::format("UE: Combined LUT 0x{:08X} raster coordinates could not be patched for size {}.", uint32_t(shader_hash), upgraded_combined_lut_size).c_str());
            }
#else
            constexpr float last_slice = float(default_combined_lut_size - 1);
            constexpr uint32_t immediate_vector = 0x00004002u;
            constexpr uint32_t original_uv_scale = std::bit_cast<uint32_t>(float(default_combined_lut_size) / last_slice);
            constexpr uint32_t original_uv_bias = std::bit_cast<uint32_t>(-0.5f / last_slice);
            constexpr std::array uv_pattern{
               immediate_vector, original_uv_scale, original_uv_scale, 0u, 0u,
               immediate_vector, original_uv_bias, original_uv_bias, 0u, 0u};
            const auto uv_matches = System::ScanMemoryForPattern(source_code, size, reinterpret_cast<const std::byte*>(uv_pattern.data()),
               sizeof(uv_pattern), false, sizeof(uint32_t));

            // The scalar slice multiplier ends the mul immediately before the UV mad.
            constexpr size_t layer_offset = 7 * sizeof(uint32_t);
            constexpr std::array layer_pattern{0x00004001u, std::bit_cast<uint32_t>(1.f / last_slice), 0x0F000032u};
            const std::byte* uv_match = uv_matches.size() == 1 ? uv_matches.front() : nullptr;
            if (uv_match && size_t(uv_match - source_code) >= layer_offset &&
                std::memcmp(uv_match - layer_offset, layer_pattern.data(), sizeof(layer_pattern)) == 0)
            {
               const size_t uv_offset = uv_match - source_code;
               if (!new_code)
               {
                  new_code = std::make_unique<std::byte[]>(size);
                  std::memcpy(new_code.get(), code, size);
                  source_code = new_code.get();
               }

               const float inv_last_slice = 1.f / float(upgraded_combined_lut_size - 1);
               const float uv_scale = float(upgraded_combined_lut_size) / float(upgraded_combined_lut_size - 1);
               const float uv_bias = -0.5f / float(upgraded_combined_lut_size - 1);
               const std::array scales{uv_scale, uv_scale};
               const std::array biases{uv_bias, uv_bias};
               std::byte* uv = new_code.get() + uv_offset;
               std::memcpy(uv - layer_offset + sizeof(uint32_t), &inv_last_slice, sizeof(float));
               std::memcpy(uv + sizeof(uint32_t), scales.data(), sizeof(scales));
               std::memcpy(uv + 6 * sizeof(uint32_t), biases.data(), sizeof(biases));
            }
            else
            {
               reshade::log::message(reshade::log::level::warning, std::format("UE: Combined LUT 0x{:08X} raster coordinates could not be patched for size {}.", uint32_t(shader_hash), upgraded_combined_lut_size).c_str());
            }
#endif
         }

         // TODO (WIP):
         // Tonemap UI background?
         // Add UI and Scene paper white (there's dither in between, and possibly other passes! Maybe we could just add a pass to scale the scene before UI draws)
         // Remove post tonemap LUT sampling dithering (it's off by default?)
         // Force "FilmWhiteClip" to 0 to make sure ~inf maps to 1, and nothing goes beyond, it'd get clipped in SDR LUTs later anyway?
         // Force "FilmBlackClip" to 0 too?
         // Add TM clipping point to be similar to SDR (Detect SDR white clipping point and skip from there up instead?)
         // Add hiding for UI (after tonemap has finished writing on swapchain)
         // Fix more ultrawide passes
         // Test hiding UI

         // Always correct the wrong luminance calculations and sRGB encode/decode to not clip near black detail
         std::vector<std::byte*> scan_matches = System::ScanMemoryForPattern(source_code, size, pattern_srgb_conversion_max, false, sizeof(uint32_t));
         if (!scan_matches.empty())
         {
            if (!new_code)
            {
               new_code = std::make_unique<std::byte[]>(size);
               std::memcpy(new_code.get(), code, size);
            }

            for (std::byte* match : scan_matches)
            {
               // Calculate offset of each match relative to original code
               size_t offset = match - source_code;
               std::memcpy(new_code.get() + offset, pattern_zero.data(), pattern_srgb_conversion_max.size());
            }
         }
         scan_matches = System::ScanMemoryForPattern(source_code, size, pattern_bt_601_luminance_vector_a, false, sizeof(uint32_t));
         scan_matches.append_range(System::ScanMemoryForPattern(source_code, size, pattern_bt_601_luminance_vector_b, false, sizeof(uint32_t)));
         if (!scan_matches.empty())
         {
            if (!new_code)
            {
               new_code = std::make_unique<std::byte[]>(size);
               std::memcpy(new_code.get(), code, size);
            }
            for (std::byte* match : scan_matches)
            {
               size_t offset = match - source_code;
               std::memcpy(new_code.get() + offset, pattern_bt_709_luminance_vector.data(), pattern_bt_709_luminance_vector.size());
            }
         }

         return new_code;
      }

      // x *= 1.05 (RGB) (pre 5.8)
      constexpr std::array<float, 3> lut_input_scaling = { 1.05f, 1.05f, 1.05f };
      // 32x LUTs UV edges
      constexpr std::array<float, 2> lut_input_mapping_scale = { 0.96875f, 0.015625f };
      constexpr auto pattern_lut_input_scaling = MakeFloatsPattern(lut_input_scaling);
      // mad (sat?) register_n.xyz * 0.96875f + 0.015625f (mapping for 32x LUT size)
      // Both patterns might happen depending on how the game compiled the shaders:
      // mad r0.xyz, r0.xyzx, l(0.968750, 0.968750, 0.968750, 0.000000), l(0.015625, 0.015625, 0.015625, 0.000000)
      // mad r0.yzw, r0.yyzw, l(0.000000, 0.968750, 0.968750, 0.968750), l(0.000000, 0.015625, 0.015625, 0.015625)
      // We could probably append further patterns to this, given they seem to always match, but it's not really needed for now.
      const std::vector<uint8_t> pattern_lut_input_mapping_scale_a = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x3F, 0x00, 0x00, 0x78, 0x3F, 0x00, 0x00, 0x78, 0x3F, 0x02, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3C, 0x00, 0x00, 0x80, 0x3C, 0x00, 0x00, 0x80, 0x3C};
      const std::vector<uint8_t> pattern_lut_input_mapping_scale_b = {0x00, 0x00, 0x78, 0x3F, 0x00, 0x00, 0x78, 0x3F, 0x00, 0x00, 0x78, 0x3F, 0x00, 0x00, 0x00, 0x00, 0x02, 0x40, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3C, 0x00, 0x00, 0x80, 0x3C, 0x00, 0x00, 0x80, 0x3C, 0x00, 0x00, 0x00, 0x00};
      const auto has_pattern = [code, size](const auto& pattern)
      {
         return !System::ScanMemoryForPattern(code, size, reinterpret_cast<const std::byte*>(pattern.data()), pattern.size(), true, sizeof(uint32_t)).empty();
      };

      // Every tonemapper encodes the LUT input in log (14 stops), which the HDR UI composite (PQ) doesn't.
      // UE 5.2+ loads the LUT scale and offset from a cbuffer, so there we match the dither instead
      // (Lumen visualization uses the same log LUT without it).
      constexpr float log_lut_scale = 1.0f / UE::CombineLUT::OriginalLogRange;
      constexpr auto pattern_log_lut_scale = MakeFloatsPattern(std::array{log_lut_scale, log_lut_scale, log_lut_scale});
      constexpr auto pattern_grain_seed = MakeFloatsPattern(std::array{543.31f});
      constexpr auto pattern_grain_scale = MakeFloatsPattern(std::array{493013.0f});

      bool found_tonemap = false;
      // If the version is unknown, Legacy HDR can still use the game's LUT if we recognize the tonemapper.
      if (enable_hdr && (!post_process_engine_version.IsKnown() || post_process_engine_version.value >= 400))
      {
         if (grading_only_legacy_lut)
         {
            constexpr bool already_scanned_for_legacy_tonemap = true; // TODO: delete? This is already detected above, see "UE::Tonemap::DeterminePermutationFromBytecode". We apply some correction patches here below but this won't matter if we fully replace the shader (our version already has the fixes).
            if (!already_scanned_for_legacy_tonemap && stage == UE::CombineLUT::Stage::Pixel && UE::CombineLUT::IsLegacyTonemapShader(code, size))
            {
               found_tonemap = true;
            }
         }
         else if (modern_lut)
         {
            found_tonemap = UE::CombineLUT::IsModernTonemapShader(code, size);
         }
         else
         {
            found_tonemap = (has_pattern(pattern_lut_input_scaling) && has_pattern(pattern_log_lut_scale) && ((has_pattern(pattern_bt_601_luminance_vector_a) && (has_pattern(pattern_lut_input_mapping_scale_a) || has_pattern(pattern_lut_input_mapping_scale_b))) || (has_pattern(pattern_grain_seed) && has_pattern(pattern_grain_scale))));
         }
      }

      if (found_tonemap)
      {
         DumpTonemapShader("Tonemap");

         std::unique_lock shader_lock(s_mutex_shader_registration);
         if (type == reshade::api::pipeline_subobject_type::pixel_shader)
         {
            shader_hashes_tonemap_candidates.pixel_shaders.emplace(uint32_t(shader_hash));
            auto_texture_format_upgrade_shader_hashes.try_emplace(uint32_t(shader_hash), std::vector<uint8_t>{0}, std::vector<uint8_t>{});
         }
         else
         {
            shader_hashes_tonemap_candidates.compute_shaders.emplace(uint32_t(shader_hash));
            auto_texture_format_upgrade_shader_hashes.try_emplace(uint32_t(shader_hash), std::vector<uint8_t>{}, std::vector<uint8_t>{0});
         }

         const char* shader_name = grading_only_legacy_lut ? "Legacy UE4 Grade/Tonemap/Encode" : "UE4/UE5 Grade/Tonemap/Encode";
#if DEVELOPMENT
         forced_shader_names.emplace(uint32_t(shader_hash), shader_name);
#endif
         shader_lock.unlock();
         reshade::log::message(reshade::log::level::info, std::format("UE: {} 0x{:08X}", shader_name, shader_hash).c_str());

         // Fix the early UE4 log LUT encoding and soften the highlights first (they add instructions), the in-place patches below then run on their output
         std::unique_ptr<std::byte[]> new_code = PatchTonemapRecipes(size, shader_object, shader_object_size, true);
         const std::byte* source_code = new_code ? new_code.get() : code;

         // Always correct the wrong luminance calculations and sRGB encode/decode to not clip near black detail.
         // These might have been fixed around 5.8 (present since 4.0) but won't hurt.
         std::vector<std::byte*> scan_matches = System::ScanMemoryForPattern(source_code, size, pattern_srgb_conversion_max, false, sizeof(uint32_t));
         if (!scan_matches.empty())
         {
            if (!new_code)
            {
               new_code = std::make_unique<std::byte[]>(size);
               std::memcpy(new_code.get(), code, size);
            }

            for (std::byte* match : scan_matches)
            {
               size_t offset = match - source_code;
               std::memcpy(new_code.get() + offset, pattern_zero.data(), pattern_srgb_conversion_max.size());
            }
         }
         scan_matches = System::ScanMemoryForPattern(source_code, size, pattern_bt_601_luminance_vector_a, false, sizeof(uint32_t));
         scan_matches.append_range(System::ScanMemoryForPattern(source_code, size, pattern_bt_601_luminance_vector_b, false, sizeof(uint32_t)));
         if (!scan_matches.empty())
         {
            if (!new_code)
            {
               new_code = std::make_unique<std::byte[]>(size);
               std::memcpy(new_code.get(), code, size);
            }
            for (std::byte* match : scan_matches)
            {
               size_t offset = match - source_code;
               std::memcpy(new_code.get() + offset, pattern_bt_709_luminance_vector.data(), pattern_bt_709_luminance_vector.size());
            }
         }

         // TODO: Patch the tonemapper to sample the combined LUT with tetrahedral interpolation.
         // Skew the input coordinates like in Watch Dogs 2, accounting for the log RGB input and sRGB output.
         // If we can patch both sides, try replacing log with a better encoding in the tonemapper and the matching decoder in the LUT builder.

         // Sample the combined LUT at its upgraded size (32 is hard-coded in the "mad" that maps the encoded color to the LUT texels centers)
         if (upgraded_combined_lut_size != default_combined_lut_size && !UE::CombineLUT::IsShaderLUTSizeVariable(post_process_engine_version.value))
         {
            const float lut_scale = float(upgraded_combined_lut_size - 1) / float(upgraded_combined_lut_size);
            const float lut_bias = 0.5f / float(upgraded_combined_lut_size);
            bool patched_lut_size = false;
            for (const auto* pattern : {&pattern_lut_input_mapping_scale_a, &pattern_lut_input_mapping_scale_b})
            {
               for (std::byte* match : System::ScanMemoryForPattern(source_code, size, *pattern, false, sizeof(uint32_t)))
               {
                  if (!new_code)
                  {
                     new_code = std::make_unique<std::byte[]>(size);
                     std::memcpy(new_code.get(), code, size);
                  }
                  const size_t offset = match - source_code;
                  for (size_t i = 0; i + sizeof(float) <= pattern->size(); i += sizeof(float))
                  {
                     float value;
                     std::memcpy(&value, new_code.get() + offset + i, sizeof(float));
                     if (value == 0.96875f) std::memcpy(new_code.get() + offset + i, &lut_scale, sizeof(float));
                     else if (value == 0.015625f) std::memcpy(new_code.get() + offset + i, &lut_bias, sizeof(float));
                  }
                  patched_lut_size = true;
               }
            }
            if (!patched_lut_size)
               reshade::log::message(reshade::log::level::error, std::format("UE: Tonemapper 0x{:08X} doesn't sample the combined LUT in the expected way, it will sample the upgraded LUT at the wrong size.", shader_hash).c_str());
         }

         // Don't multiply the LUT output by 1.05, our LUTs aren't divided by it
         if (HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::FixOutputScale))
         {
            const auto scale_matches = System::ScanMemoryForPattern(source_code, size, reinterpret_cast<const std::byte*>(pattern_lut_input_scaling.data()), pattern_lut_input_scaling.size(), false, sizeof(uint32_t));
            if (scale_matches.empty())
               reshade::log::message(reshade::log::level::error, std::format("UE: Tonemapper 0x{:08X} doesn't scale the combined LUT output in the expected way, it will sample the upgraded LUT with the wrong scale.", shader_hash).c_str());
            for (std::byte* match : scale_matches)
            {
               if (!new_code)
               {
                  new_code = std::make_unique<std::byte[]>(size);
                  std::memcpy(new_code.get(), code, size);
               }
               const size_t offset = match - source_code;
               constexpr float one = 1.f;
               for (size_t i = 0; i < pattern_lut_input_scaling.size(); i += sizeof(float))
                  std::memcpy(new_code.get() + offset + i, &one, sizeof(float));
            }
         }

         // Encode the LUT input with a bigger log range
         if (HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::ExtendLogRange))
         {
            if (!new_code)
            {
               new_code = std::make_unique<std::byte[]>(size);
               std::memcpy(new_code.get(), code, size);
            }
            if (!PatchCombinedLUTLogRange(new_code.get(), size, UE::CombineLUT::GetLogRange(combined_lut_upgrades), true))
               reshade::log::message(reshade::log::level::error, std::format("UE: Tonemapper 0x{:08X} doesn't encode the combined LUT input in the expected way, it will sample the upgraded LUT with the wrong range.", shader_hash).c_str());
         }

         if (auto patched = UE::Tonemap::Patch(new_code ? new_code.get() : code, size, game_info.id))
            return patched;

         return new_code;
      }

#if ENABLE_SR
      // SSAO Detection
      {
         SSAOShaderInfo ssao_info;
         if (IsUE4SSAOCandidate(code, size, ssao_info))
         {
            reshade::log::message(reshade::log::level::info, std::format("UE4: Detected UE4 SSAO shader. Hash: 0x{:08X}", shader_hash).c_str());
            const std::unique_lock ssao_lock(ssao_mutex);
            if (type == reshade::api::pipeline_subobject_type::pixel_shader)
               shader_hashes_SSAO.pixel_shaders.emplace(static_cast<unsigned long>(shader_hash));
            else
               shader_hashes_SSAO.compute_shaders.emplace(static_cast<unsigned long>(shader_hash));

            ssao_shader_info_map.emplace(shader_hash, ssao_info);
         }
      }

      // Dithering Detection and Modification
      if (enable_dithering_fix)
      {
         DitheringShaderInfo dither_info;
         if (IsUE4DitheringShader(code, size, shader_hash, dither_info))
         {
            const char* dither_type_str = "Unknown";
            switch (dither_info.type)
            {
            case DitheringType::Texture_ScreenSpace:
               dither_type_str = "Texture_ScreenSpace";
               break;
            default:
               break;
            }

            reshade::log::message(reshade::log::level::info,
               std::format("UE4: Detected dithering shader. Hash: 0x{:08X}, Type: {}, TexSize: {}x{}, TextureReg: t{}, HasDiscard: {}, Modifiable: {}",
                  shader_hash, dither_type_str, dither_info.noise_texture_size, dither_info.noise_texture_size,
                  dither_info.noise_texture_register, dither_info.has_discard, dither_info.modification_supported)
                  .c_str());

            std::unique_lock dither_lock(dithering_mutex);
            if (type == reshade::api::pipeline_subobject_type::pixel_shader)
               shader_hashes_Dithering.pixel_shaders.emplace(static_cast<unsigned long>(shader_hash));
            else
               shader_hashes_Dithering.compute_shaders.emplace(static_cast<unsigned long>(shader_hash));

            dithering_shader_info_map.emplace(shader_hash, dither_info);
            dither_lock.unlock();

            // Attempt to modify the shader
            // For Texture_ScreenSpace:
            //   - No discard: Replace SAMPLE with MOV 0.5 (neutral noise)
            //   - Has discard: Inject cbuffer for temporal randomization (TODO)
            bool should_modify = dither_info.modification_supported;

            if (should_modify)
            {
               auto modified = ModifyDitheringShader(code, size, dither_info);
               if (modified)
               {
                  reshade::log::message(reshade::log::level::info,
                     std::format("UE4: Successfully modified dithering shader. Hash: 0x{:08X}", shader_hash).c_str());
                  return modified;
               }
            }
         }
      }

      // TAA Detection (only if we haven't found TAA yet)
      {
         const std::shared_lock lock(s_mutex_shader_registration);
         if (!shader_hashes_TAA.Empty())
            return nullptr;
      }

      TAAShaderInfo taa_shader_info = {};
      bool is_taa_candidate = IsUE4TAACandidate(code, size, shader_hash, taa_shader_info) && FindShaderInfo(code, size, taa_shader_info);
      if (is_taa_candidate)
      {
         reshade::log::message(reshade::log::level::info, std::format("UE4: Detected UE4 TAA shader Candidate. Hash: 0x{:08X}", shader_hash).c_str());
         const std::unique_lock lock(s_mutex_shader_registration);
         if (!shader_hashes_TAA.Empty())
            return nullptr;
         if (type == reshade::api::pipeline_subobject_type::pixel_shader)
            shader_hashes_TAA_Candidates.pixel_shaders.emplace(static_cast<unsigned long>(shader_hash));
         else if (type == reshade::api::pipeline_subobject_type::compute_shader)
            shader_hashes_TAA_Candidates.compute_shaders.emplace(static_cast<unsigned long>(shader_hash));
         if (global_cb_info.clip_to_prev_clip_start_index == -1)
            global_cb_info.clip_to_prev_clip_start_index = taa_shader_info.clip_to_prev_clip_start_index;
         ASSERT_ONCE(global_cb_info.clip_to_prev_clip_start_index == taa_shader_info.clip_to_prev_clip_start_index); // Check if there is any mismatch, if it happens we should probably keep highest index.
         global_cb_info.clip_to_prev_clip_start_index = taa_shader_info.clip_to_prev_clip_start_index;
         taa_shader_candidate_info.emplace(shader_hash, taa_shader_info);
      }
#endif // ENABLE_SR

      return nullptr; // Return nullptr to use the original shader
   }

   static void OnDestroyResource(reshade::api::device* device, reshade::api::resource reshade_resource)
   {
      ID3D11Resource* resource = (ID3D11Resource*)reshade_resource.handle;

      DeviceData* device_data = device->get_private_data<DeviceData>();
      if (device_data == nullptr || device_data->game == nullptr) // Shutdown safety
         return;
      GameDeviceDataUnrealEngine& game_device_data = GetGameDeviceData(*device_data);

      // Releasing cached COM objects can re-enter this callback.
      decltype(game_device_data.combined_luts)::node_type removed;
      {
         const std::unique_lock lock(game_device_data.combined_luts_mutex);
         removed = game_device_data.combined_luts.extract(resource);
      }
   }

   // Expects "game_device_data.combined_luts_mutex" to be locked in write
   CombinedLUTData* TryCreateCombinedLUT(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data, ID3D11Resource* resource, bool allow_create = true, bool force_unordered_access = force_combined_lut_compute_shader_upgrade)
   {
      if (!resource) return nullptr;

      GameDeviceDataUnrealEngine& game_device_data = GetGameDeviceData(device_data);

      D3D11_RESOURCE_DIMENSION resource_type;
      resource->GetType(&resource_type);

      CombinedLUTData* combined_lut_data = nullptr;
      bool matched_texture = false;

      // If we already had it, re-use it directly
      auto it = game_device_data.combined_luts.find(resource);
      if (it != game_device_data.combined_luts.end())
      {
         combined_lut_data = &(it->second);
         matched_texture = true;
      }
      else if (allow_create)
      {
         if (resource_type == D3D11_RESOURCE_DIMENSION_TEXTURE3D)
         {
            ID3D11Texture3D* texture3d = (ID3D11Texture3D*)resource;
            D3D11_TEXTURE3D_DESC desc;
            texture3d->GetDesc(&desc);
            if (desc.Width == game_device_data.combined_lut_size && desc.Height == game_device_data.combined_lut_size && desc.Depth == game_device_data.combined_lut_size)
            {
               matched_texture = true;
            }
         }
         else if (resource_type == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
         {
            ID3D11Texture2D* texture2d = (ID3D11Texture2D*)resource;
            D3D11_TEXTURE2D_DESC desc;
            texture2d->GetDesc(&desc);
            if (desc.Width == (game_device_data.combined_lut_size * game_device_data.combined_lut_size) && desc.Height == game_device_data.combined_lut_size)
            {
               matched_texture = true;
            }
         }

         // The actual mirrored LUT data might not have been added to the list yet, so do so. The texture is always attempted a re-create below.
         // If this maps to a resource that isn't a LUT, then we don't care for it.
         if (matched_texture)
         {
            combined_lut_data = &(game_device_data.combined_luts.try_emplace(resource).first->second);
         }
      }

      if (matched_texture)
      {
         const bool combined_lut_texture_is_3d = (resource_type == D3D11_RESOURCE_DIMENSION_TEXTURE3D);
         if (!combined_lut_data->upgraded_lut_texture || game_device_data.combined_lut_texture_is_3d != combined_lut_texture_is_3d)
         {
            if (combined_lut_texture_is_3d)
            {
               // Use FP16 as format because we can do HDR in sRGB encode (we couldn't change the whole post process pipeline to HDR10).
               // "force_original_combined_lut_shaders" needs the RT flag. All LUTs are recreated when it's toggled live.
               combined_lut_data->upgraded_lut_texture = (com_ptr<ID3D11Resource>&&)CloneTexture<ID3D11Texture3D>(native_device, (ID3D11Texture3D*)resource, DXGI_FORMAT_R16G16B16A16_FLOAT, force_unordered_access ? D3D11_BIND_UNORDERED_ACCESS : 0, (force_original_combined_lut_shaders || !force_unordered_access) ? 0 : D3D11_BIND_RENDER_TARGET, false, false, native_device_context);
               // Make the mirrored LUT match the size our shaders write, if it differs from the game's LUT size.
               // This can't currently happen, as the precision upgrade is disabled if "r.LUT.Size" can't be set, but it's kept in case that ever changes.
               if (upgraded_combined_lut_size != game_device_data.combined_lut_size)
               {
                  // Create the upgraded LUT at the upgraded size
                  com_ptr<ID3D11Texture3D> original_size_texture = (ID3D11Texture3D*)combined_lut_data->upgraded_lut_texture.get();
                  D3D11_TEXTURE3D_DESC desc;
                  original_size_texture->GetDesc(&desc);
                  desc.Width = desc.Height = desc.Depth = upgraded_combined_lut_size;
                  com_ptr<ID3D11Texture3D> resized_texture;
                  native_device->CreateTexture3D(&desc, nullptr, &resized_texture);
                  combined_lut_data->upgraded_lut_texture = resized_texture.get();
               }
            }
            else
            {
               ASSERT(resource_type == D3D11_RESOURCE_DIMENSION_TEXTURE2D); // Make sure it's not 1D
               ASSERT(false); // TODO: add support for 2D LUTs, as of now we only create "UE::CombineLUT::DefaultDimensions" permutations, because 2D were never used in UE4+ on DX11/DX12 (on a vanilla engine)
               combined_lut_data->upgraded_lut_texture = (com_ptr<ID3D11Resource>&&)CloneTexture<ID3D11Texture2D>(native_device, (ID3D11Texture2D*)resource, DXGI_FORMAT_R16G16B16A16_FLOAT, force_unordered_access ? D3D11_BIND_UNORDERED_ACCESS : 0, (force_original_combined_lut_shaders || !force_unordered_access) ? 0 : D3D11_BIND_RENDER_TARGET, false, false, native_device_context);
            }

            combined_lut_data->upgraded_lut_texture_srv.reset();
            combined_lut_data->upgraded_lut_texture_uav.reset();
            combined_lut_data->upgraded_lut_texture_rtv.reset();
            native_device->CreateShaderResourceView(combined_lut_data->upgraded_lut_texture.get(), nullptr, &combined_lut_data->upgraded_lut_texture_srv);
            native_device->CreateUnorderedAccessView(combined_lut_data->upgraded_lut_texture.get(), nullptr, &combined_lut_data->upgraded_lut_texture_uav); // This might fail
            native_device->CreateRenderTargetView(combined_lut_data->upgraded_lut_texture.get(), nullptr, &combined_lut_data->upgraded_lut_texture_rtv); // This might fail

            game_device_data.combined_lut_texture_is_3d = combined_lut_texture_is_3d;
         }

         return combined_lut_data;
      }

      return nullptr;
   }

   bool IsDrawingOnSwapChain(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data, reshade::api::shader_stage stages)
   {
      bool is_compute_shader = stages == reshade::api::shader_stage::all_compute;

      ID3D11View* view;
      com_ptr<ID3D11RenderTargetView> rtv;
      com_ptr<ID3D11UnorderedAccessView> uav;
      if (is_compute_shader)
      {
         native_device_context->CSGetUnorderedAccessViews(0, 1, &uav);
         view = uav.get();
      }
      else
      {
         native_device_context->OMGetRenderTargets(1, &rtv, nullptr);
         view = rtv.get();
      }
      if (view)
      {
         com_ptr<ID3D11Resource> rt_resource;
         view->GetResource(&rt_resource);
      
         const std::shared_lock lock(device_data.mutex);
         bool is_swapchain = device_data.back_buffers.contains((uint64_t)rt_resource.get());
         if (is_swapchain)
         {
            return true;
         }
      }
      return false;
   }

   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      GameDeviceDataUnrealEngine& game_device_data = GetGameDeviceData(device_data);
      bool is_compute_shader = stages == reshade::api::shader_stage::all_compute;

      // TODO: optimize this?
      std::shared_lock shader_lock(s_mutex_shader_registration);
      // Any draw after this uses the post tonemap versions of the shaders (see "remove_post_tonemap_output_clamps")
      const bool is_tonemap_candidate = original_shader_hashes.Contains(shader_hashes_tonemap_candidates);
      if (is_tonemap_candidate)
         game_device_data.drew_tonemapper = true;
      if (!is_compute_shader && cmd_list_data.pipeline_state_original_pixel_shader.handle != 0)
      {
         if (tonemap_shader_permutations.contains(uint32_t(original_shader_hashes.pixel_shaders[0])))
            game_device_data.drew_tonemapper = true;
      }
      bool use_legacy_hdr_local = use_legacy_hdr || shader_hashes_combined_lut_candidates.Empty();
      const bool is_combined_lut_candidate = hdr_enabled && !use_legacy_hdr_local && original_shader_hashes.Contains(shader_hashes_combined_lut_candidates);
      shader_lock.unlock();

      // TODO: verify splitscreen (It Takes Two works IIRC)
      // Only works in non split screen games?
      if (game_device_data.drew_tonemapper && !cmd_list_data.is_drawing_ui)
      {
         cmd_list_data.is_drawing_ui = IsDrawingOnSwapChain(native_device, native_device_context, device_data, stages);
      }

      // If we have registered a customized tonemapper permutation, it'd mean we are a version before UE 4.8, which had tonemapping done per pixel and not through a combined LUT
      if (!is_compute_shader && hdr_enabled && custom_shaders_enabled && test_index != 15 && !cmd_list_data.pipeline_state_has_custom_pixel_shader && original_draw_dispatch_func && *original_draw_dispatch_func)
      {
         uint32_t permutation_key = 0;
         UE::Tonemap::Permutation permutation;
         {
            const std::shared_lock lock(s_mutex_shader_registration);
            const auto found_permutation = tonemap_shader_permutations.find(uint32_t(original_shader_hashes.pixel_shaders[0]));
            if (found_permutation != tonemap_shader_permutations.end())
            {
               permutation = found_permutation->second;
               permutation_key = permutation.Key();
            }
         }
         if (permutation_key != 0)
         {
            com_ptr<ID3D11PixelShader> replacement_shader;
            {
               const std::shared_lock lock(s_mutex_shader_objects);
               const auto found_shader = device_data.native_pixel_shaders.find(permutation_key);
               if (found_shader != device_data.native_pixel_shaders.end()) replacement_shader = found_shader->second;
            }
            if (replacement_shader)
            {
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaSettings);

               // Keep the game's draw arguments and scene bindings; swap only the pixel shader.
               com_ptr<ID3D11PixelShader> original_shader;
               native_device_context->PSGetShader(&original_shader, nullptr, nullptr);
               native_device_context->PSSetShader(replacement_shader.get(), nullptr, 0);
               (*original_draw_dispatch_func)();
               native_device_context->PSSetShader(original_shader.get(), nullptr, 0);

               game_device_data.upgraded_tonemap_active = true;
               game_device_data.drew_tonemapper = true;

               // Upgrade all passes from now on!
               enable_chain_indirect_texture_format_upgrades = ChainTextureFormatUpgradesType::DirectAndIndirectDependencies;
               cmd_list_data.enable_chain_indirect_texture_format_upgrades = uint(enable_chain_indirect_texture_format_upgrades);
#if DEVELOPMENT
               cmd_list_data.display_encoding = DisplayEncodingType::sRGB;
#endif
               cmd_list_data.is_drawing_ui = IsDrawingOnSwapChain(native_device, native_device_context, device_data, stages);

               return DrawOrDispatchOverrideType::Replaced;
            }
         }
      }

      if (is_combined_lut_candidate && test_index != 15 && custom_shaders_enabled)
      {
         const uint32_t shader_hash = is_compute_shader ? original_shader_hashes.compute_shaders[0] : original_shader_hashes.pixel_shaders[0];

         // Search in the map of shader hash keys we have created, to see if any matches
         uint32_t selected_shader_permutation_key = 0;
         UE::CombineLUT::Permutation selected_shader_permutation;
         {
            const std::shared_lock lock(s_mutex_shader_registration);
            const auto found_shader_permutation = combined_lut_permutations.find(shader_hash);
            if (found_shader_permutation != combined_lut_permutations.end())
            {
               selected_shader_permutation = found_shader_permutation->second;
               selected_shader_permutation_key = selected_shader_permutation.Key();
            }
         }

         if (selected_shader_permutation_key != 0)
         {
            com_ptr<ID3D11Resource> resource;
            if (is_compute_shader)
            {
               com_ptr<ID3D11UnorderedAccessView> view;
               native_device_context->CSGetUnorderedAccessViews(0, 1, &view);
               if (view) view->GetResource(&resource);
            }
            else
            {
               com_ptr<ID3D11RenderTargetView> view;
               native_device_context->OMGetRenderTargets(1, &view, nullptr);
               if (view) view->GetResource(&resource);
            }

            // Add a key to the LUTs resources map we can identify it quickly later, without adding a strong reference that would keep it alive forever. Or a raw ptr reference that would risk overlaps.
            if (resource)
            {
               CombinedLUTData* combined_lut_data_ptr = nullptr;
               bool combined_lut_is_new = true;
               bool combined_lut_has_changed = false;
               std::unique_lock combined_luts_lock(game_device_data.combined_luts_mutex);

               if (!ShouldInlineCombinedLUTUpgrade())
               {
                  auto result = game_device_data.combined_luts.try_emplace(resource.get());
                  combined_lut_data_ptr = &result.first->second;
                  combined_lut_is_new = result.second;
                  if (!combined_lut_is_new)
                  {
                     combined_lut_has_changed = combined_lut_data_ptr->permutation.Key() != selected_shader_permutation.Key();
                  }
#if DEVELOPMENT
                  if (combined_lut_is_new)
                     reshade::log::message(reshade::log::level::info, std::format("UE: Tracking combined LUT 0x{:X} (shader 0x{:08X}).", reinterpret_cast<uintptr_t>(resource.get()), shader_hash).c_str());
#endif
               }

               // The cached state is kept up to date on Luma shader recompiles by "OnNativeShadersRecreated()"
               com_ptr<ID3D11PixelShader> found_ps = (combined_lut_data_ptr && !combined_lut_has_changed && combined_lut_data_ptr->graphics_state_stack.IsValid()) ? combined_lut_data_ptr->graphics_state_stack.state->ps : nullptr;
               com_ptr<ID3D11ComputeShader> found_cs = (combined_lut_data_ptr && !combined_lut_has_changed && combined_lut_data_ptr->compute_state_stack.IsValid()) ? combined_lut_data_ptr->compute_state_stack.state->cs : nullptr;
               // The replacement shader stage might have been influenced by "force_combined_lut_compute_shader_upgrade" etc, so it might differ from the original engine one.
               const bool replacement_shader_is_compute = selected_shader_permutation.stage == UE::CombineLUT::Stage::Compute;
               bool has_found_shader = replacement_shader_is_compute ? found_cs.get() != nullptr : found_ps.get() != nullptr;
               if (!has_found_shader)
               {
                  const std::shared_lock lock(s_mutex_shader_objects);
                  if (replacement_shader_is_compute)
                  {
                     const auto found_shader = device_data.native_compute_shaders.find(selected_shader_permutation_key);
                     if (found_shader != device_data.native_compute_shaders.end())
                        found_cs = found_shader->second;
                     has_found_shader = found_cs.get() != nullptr;
                  }
                  else
                  {
                     const auto found_shader = device_data.native_pixel_shaders.find(selected_shader_permutation_key);
                     if (found_shader != device_data.native_pixel_shaders.end())
                        found_ps = found_shader->second;
                     has_found_shader = found_ps.get() != nullptr;
                  }
               }
               ASSERT_ONCE(has_found_shader || combined_lut_permutations_pending); // We don't we have a matching shader? Late registered ones aren't compiled until the next present
               if (!has_found_shader)
                  return DrawOrDispatchOverrideType::None;

               // This never changes after boot
               game_device_data.combined_lut_uses_compute = is_compute_shader;

               // Instantly draw, never cache the draw call data nor create a LUT texture copy
               if (ShouldInlineCombinedLUTUpgrade())
               {
                  game_device_data.upgraded_combined_lut_active = true;

                  if (!force_original_combined_lut_shaders)
                  {
                     // Set our custom shader
                     if (is_compute_shader)
                     {
                        native_device_context->CSSetShader(found_cs.get(), nullptr, 0);
                        Trace::Marker(native_device_context, "Customized Tonemap LUT CS");
                     }
                     else
                     {
                        native_device_context->PSSetShader(found_ps.get(), nullptr, 0);
                        Trace::Marker(native_device_context, "Customized Tonemap LUT PS");
                     }
                  }
                  return DrawOrDispatchOverrideType::None;
               }

               CombinedLUTData& combined_lut_data = *combined_lut_data_ptr;

               // We always need to stash the latest state in case this wasn't the first draw and any parameters changed
               if (is_compute_shader)
               {
                  combined_lut_data.compute_state_stack = DrawStateStack<DrawStateStackType::Compute>();
                  combined_lut_data.compute_state_stack.Cache(native_device_context, device_data.uav_max_count);
                  // Cache inputs only: retaining the original output prevents its destruction callback.
                  if (!direct_combined_lut_upgrade)
                  {
                     for (auto& view : combined_lut_data.compute_state_stack.state->unordered_access_views)
                        view.reset();
                  }

                  // Clone cbuffers as it's the LUT parameters, they will change every frame.
                  // Modern UE (5.1+) has a "working/rendering color space" CB in slot 1, but that one is persistent so we don't need to clone it.
                  combined_lut_data.compute_state_stack.state->constant_buffers[0] = CloneResourceTyped<ID3D11Buffer>(native_device, native_device_context, combined_lut_data.compute_state_stack.state->constant_buffers[0].get());

                  combined_lut_data.original_cs = combined_lut_data.compute_state_stack.state->cs;
                  // Cache the replaced shader so later we won't have to worry about searching it again (NOTE: this might miss on Luma shader recompiles if the LUT doesn't build every frame).
                  combined_lut_data.compute_state_stack.state->cs = found_cs;
               }
               else
               {
                  combined_lut_data.graphics_state_stack = DrawStateStack<DrawStateStackType::ExtendedGraphics>();
                  combined_lut_data.graphics_state_stack.Cache(native_device_context, device_data.uav_max_count);
                  auto& graphics_state = *combined_lut_data.graphics_state_stack.state;
                  if (!direct_combined_lut_upgrade)
                  {
                     for (auto& view : graphics_state.render_target_views)
                        view.reset();
                     for (auto& view : graphics_state.unordered_access_views)
                        view.reset();
                     graphics_state.depth_stencil_view.reset();
                  }

                  // Make a clone of the vertex buffer as it might be overwritten by UE. We only need the first one.
                  combined_lut_data.graphics_state_stack.state->vertex_buffers[0] = CloneResourceTyped<ID3D11Buffer>(native_device, native_device_context, combined_lut_data.graphics_state_stack.state->vertex_buffers[0].get());

                  combined_lut_data.graphics_state_stack.state->constant_buffers[0] = CloneResourceTyped<ID3D11Buffer>(native_device, native_device_context, combined_lut_data.graphics_state_stack.state->constant_buffers[0].get());

                  combined_lut_data.original_ps = combined_lut_data.graphics_state_stack.state->ps;
                  combined_lut_data.graphics_state_stack.state->ps = found_ps;

                  if (force_combined_lut_compute_shader_upgrade)
                  {
                     auto& compute_state = combined_lut_data.compute_state_stack.state;
                     compute_state = std::make_unique<DrawStateStack<DrawStateStackType::Compute>::State>();
                     const auto& pixel_state = *combined_lut_data.graphics_state_stack.state;

                     compute_state->cs = found_cs;
                     compute_state->uav_num = device_data.uav_max_count;
#if ENABLE_SHADER_CLASS_INSTANCES
                     compute_state->cs_instances_count = 0;
#endif
                     // Reuse the graphics pass inputs.
                     std::copy_n(pixel_state.samplers_state, std::size(pixel_state.samplers_state), compute_state->samplers_state);
                     std::copy_n(pixel_state.shader_resource_views, std::size(pixel_state.shader_resource_views), compute_state->shader_resource_views);
                     std::copy_n(pixel_state.constant_buffers, std::size(pixel_state.constant_buffers), compute_state->constant_buffers);
                     std::copy_n(pixel_state.constant_buffers_first_constant, std::size(pixel_state.constant_buffers_first_constant), compute_state->constant_buffers_first_constant);
                     std::copy_n(pixel_state.constant_buffers_num_constant, std::size(pixel_state.constant_buffers_num_constant), compute_state->constant_buffers_num_constant);
                  }
               }

               combined_lut_data.permutation = selected_shader_permutation;

               combined_lut_data.pending_rebuild = true;
            }
         }

         // Let the original call run with the replaced shader
         return DrawOrDispatchOverrideType::None;
      }

      // TODO: filter them to a more optimized list after confirming them. Do the direct custom draw calls.
      // Find the shader that reads the tonemap LUT to do the per tonemapping.
      // This usually happens after every other post process and TAA, just before UI, and directly writes on the swapchain.
      if (hdr_enabled && is_tonemap_candidate && test_index != 15 && custom_shaders_enabled)
      {
         // This pass is meant for "modern" (non legacy) UE4+ final scene post process shader that uses a LUT for grade/tonemap/encode (instead of doing tonemap per pixel).
         ASSERT_ONCE(!UE::CombineLUT::IsGradingOnlyLegacyVersion(post_process_engine_version.value));

         // UE 5.8 uses up to 11 SRVs, the LUT can be the last one. Scan up to 12 for potential future compatibility.
         constexpr size_t srvs_to_scan = 12;
         com_ptr<ID3D11ShaderResourceView> shader_resources[srvs_to_scan];
         constexpr UINT srv_count = ARRAYSIZE(shader_resources);
         com_ptr<ID3D11Resource> target_resource;
         if (is_compute_shader)
         {
            native_device_context->CSGetShaderResources(0, srv_count, &shader_resources[0]);

            com_ptr<ID3D11UnorderedAccessView> target_view;
            native_device_context->CSGetUnorderedAccessViews(0, 1, &target_view);
            if (target_view) target_view->GetResource(&target_resource);
         }
         else
         {
            native_device_context->PSGetShaderResources(0, srv_count, &shader_resources[0]);

            com_ptr<ID3D11RenderTargetView> target_view;
            native_device_context->OMGetRenderTargets(1, &target_view, nullptr);
            if (target_view) target_view->GetResource(&target_resource);
         }

#if DEVELOPMENT || !ENABLE_SR
         if (target_resource)
         {
            uint4 rt_size;
            DXGI_FORMAT rt_format;
            GetResourceInfo(target_resource.get(), rt_size, rt_format);

#if ENABLE_SR
            uint4 taa_rt_size;
            DXGI_FORMAT taa_rt_format;
            // TODO: check case where DLSS didn't run! This would break if we had a secondary scale that isn't 100%. Also check the original (pre-replacement) texture, it should be targeting a UNORM here (it'd always be the case if not in UE5.8+ when preserving post process alpha), whether it's the swapchain or not.
            GetResourceInfo(game_device_data.sr_drawn_output.get(), taa_rt_size, taa_rt_format); // These should always match even if the scene had black bars. It's the primary upcale output size. The secondary upscale is after TAA.

            const auto Align4 = [](uint32_t size) { return (size + 3u) & ~3u; };

            // Check against padding as UE always adds it to textures
            const bool rt_sizes_match = (taa_rt_size.x >= rt_size.x && taa_rt_size.x <= Align4(rt_size.x)) && (taa_rt_size.y >= rt_size.y && taa_rt_size.y <= Align4(rt_size.y));
            if (game_device_data.sr_drawn_output && !rt_sizes_match)
            {
               // Pooled textures can be larger than the view. Continue looking for the LUT below.
               static std::atomic<bool> logged_size_mismatch = false;
               if (!logged_size_mismatch.exchange(true))
                  reshade::log::message(reshade::log::level::info, std::format("UE: Tonemapper target {}x{}, SR output {}x{}.", rt_size.x, rt_size.y, taa_rt_size.x, taa_rt_size.y).c_str());
            }
#else
            // Tonemapper writes to textures matching the backbuffer size, unless UE has secondary scaling active, in that case the resolution will be lower.
            // If the scene has black bars, the texture here will still include them, even if the viewport won't.
            float min_backbuffer_aspect_ratio_match = device_data.output_resolution.x <= device_data.output_resolution.y ? ((float)(device_data.output_resolution.x - texture_format_upgrades_2d_aspect_ratio_pixel_threshold) / (float)device_data.output_resolution.y) : ((float)device_data.output_resolution.x / (float)(device_data.output_resolution.y + texture_format_upgrades_2d_aspect_ratio_pixel_threshold));
            float max_backbuffer_aspect_ratio_match = device_data.output_resolution.x <= device_data.output_resolution.y ? ((float)(device_data.output_resolution.x + texture_format_upgrades_2d_aspect_ratio_pixel_threshold) / (float)device_data.output_resolution.y) : ((float)device_data.output_resolution.x / (float)(device_data.output_resolution.y - texture_format_upgrades_2d_aspect_ratio_pixel_threshold));
            float resource_aspect_ratio = (float)rt_size.x / (float)rt_size.y;
            if (resource_aspect_ratio < min_backbuffer_aspect_ratio_match || resource_aspect_ratio > max_backbuffer_aspect_ratio_match)
            {
               // This is not a tonemapper pass that is writing to the backbuffer.
               return DrawOrDispatchOverrideType::None; // TODO: this isn't always the case, just check for a minimize size... Also we have padding problems here
            }
#endif
         }
#endif

         game_device_data.drew_tonemapper = true;

         // Never indirect upgrade textures until the first time we incur in this, otherwise we'd risk doing indirect upgrades before the first tonemapper call, which would be unintended
         enable_chain_indirect_texture_format_upgrades = ChainTextureFormatUpgradesType::DirectAndIndirectDependencies;

         // Only do indirect upgrades after tonemapping to avoid any risk for false positives that could lead to graphical glitches or crashes.
         // UE uses one command list in DX11 so it's not a problem.
         cmd_list_data.enable_chain_indirect_texture_format_upgrades = (uint)enable_chain_indirect_texture_format_upgrades;
         ASSERT_ONCE(cmd_list_data.is_primary);
#if DEVELOPMENT
         // From now on the backbuffer holds encoded colors, not linear anymore.
         cmd_list_data.display_encoding = DisplayEncodingType::sRGB;
#endif
         // The first shader that draws on the swapchain from tonemapping onwards (after tonemap post process effects, FXAA, TAA, upscaling etc) is the last non UI shader.
         // UE only has one command list / render thread.
         cmd_list_data.is_drawing_ui = IsDrawingOnSwapChain(native_device, native_device_context, device_data, stages);

         // The final fullscreen tonemap/encode/grading pass is usually a pixel shader, unless some setting was changed by the devs
         const auto shader_hash = is_compute_shader ? original_shader_hashes.compute_shaders[0] : original_shader_hashes.pixel_shaders[0];

         // Nothing to do here, we already did an inline lut upgrade.
         if (!use_legacy_hdr_local && inline_combined_lut_upgrade)
         {
            game_device_data.upgraded_tonemap_active = game_device_data.upgraded_combined_lut_active.load(); // Our best guess

            return DrawOrDispatchOverrideType::None;
         }

         std::unique_lock combined_luts_lock(game_device_data.combined_luts_mutex);

         // Force fallback on legacy method if this seems to be a tonemapper pass but we haven't found any LUTs yet (we likely never will?).
         if (!use_legacy_hdr_local && (!inline_combined_lut_upgrade && game_device_data.combined_luts.empty()))
         {
            use_legacy_hdr_local = true;
         }

         int32_t lut_srv_index = -1;
         CombinedLUTData* combined_lut_data = nullptr;
         for (size_t i = 0; i < srv_count; i++)
         {
            if (shader_resources[i] == nullptr)
               continue; // There can be gaps so don't break the loop
            com_ptr<ID3D11Resource> resource;
            shader_resources[i]->GetResource(&resource);

            const bool force_unordered_access = use_legacy_hdr_local || force_combined_lut_compute_shader_upgrade; // Legacy HDR method LUTs always use CS for drawing
            combined_lut_data = TryCreateCombinedLUT(native_device, native_device_context, device_data, resource.get(), use_legacy_hdr_local, force_unordered_access);

            if (combined_lut_data != nullptr)
            {
               combined_lut_data->is_main_scene = true;
               // Don't store the swapchain here, it's a strong reference so it'd make resizes crash (we don't need to cache it if it's the swapchain anyway as we'd be done after)
               combined_lut_data->tonemapper_texture = cmd_list_data.is_drawing_ui ?  nullptr : target_resource.get();
               lut_srv_index = i;
               break;
            }
         }

         ASSERT_ONCE(combined_lut_data); // Expected to be valid here with "use_legacy_hdr" false (and usually, for true as well).

         // Luma legacy HDR LUT upgrade draw path
         if (lut_srv_index >= 0 && combined_lut_data && combined_lut_data->upgraded_lut_texture.get())
         {
            UE::CombineLUT::Stage combined_lut_stage = combined_lut_data->permutation.stage;
            // The original shaders can only be drawn through the stage the game used, even if our replacement was forced to compute
            if (force_original_combined_lut_shaders || direct_combined_lut_upgrade)
            {
               combined_lut_stage = combined_lut_data->original_cs.get() ? UE::CombineLUT::Stage::Compute : UE::CombineLUT::Stage::Pixel;
            }
            bool has_valid_state_data = (combined_lut_stage == UE::CombineLUT::Stage::Compute) ? combined_lut_data->compute_state_stack.IsValid() : combined_lut_data->graphics_state_stack.IsValid();
            if (!use_legacy_hdr_local && !has_valid_state_data)
            {
               ASSERT_ONCE(has_valid_state_data); // This should never happen.
               use_legacy_hdr_local = true;
            }
            
            if (!use_legacy_hdr_local)
            {
               if (combined_lut_data->pending_rebuild)
               {
                  if (combined_lut_stage == UE::CombineLUT::Stage::Compute)
                  {
                     DrawStateStack<DrawStateStackType::Compute> temp_state_stack;
                     temp_state_stack.Cache(native_device_context, device_data.uav_max_count);

                     if (!direct_combined_lut_upgrade)
                        combined_lut_data->compute_state_stack.state->unordered_access_views[0] = combined_lut_data->upgraded_lut_texture_uav;

                     combined_lut_data->compute_state_stack.Restore(native_device_context);

                     // Note: this might actually end up producing more HDR highlights because there's no clipping at 1 (unless there's an SDR LUT) in the original combine LUT shader.
                     if (force_original_combined_lut_shaders)
                        native_device_context->CSSetShader(combined_lut_data->original_cs.get(), nullptr, 0);

                     SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::compute, LumaConstantBufferType::LumaSettings);

                     // Mirror the thread size from the shader, which might not match the original one (Luma might customize its own native mirrored LUT shader, but it might also patch the original as its created).
                     const UINT thread_group_size = combined_lut_data->permutation.ThreadGroupSize();
                     const UINT groups = (upgraded_combined_lut_size + thread_group_size - 1) / thread_group_size;
                     const bool volume = combined_lut_data->permutation.dimensions == UE::CombineLUT::Dimensions::Volume3D;
                     const UINT groups_x = volume ? groups : (upgraded_combined_lut_size * upgraded_combined_lut_size + thread_group_size - 1) / thread_group_size;
                     native_device_context->Dispatch(groups_x, groups, volume ? groups : 1);
                     Trace::CustomDispatch(native_device_context, "Custom Tonemap LUT", groups_x, groups, volume ? groups : 1);
                     Trace::Marker(native_device_context, "Custom Tonemap LUT CS", combined_lut_data->upgraded_lut_texture_uav.get());

                     temp_state_stack.Restore(native_device_context);
                  }
                  else
                  {
                     DrawStateStack<DrawStateStackType::ExtendedGraphics> temp_state_stack;
                     temp_state_stack.Cache(native_device_context, device_data.uav_max_count);

                     if (!direct_combined_lut_upgrade)
                        combined_lut_data->graphics_state_stack.state->render_target_views[0] = combined_lut_data->upgraded_lut_texture_rtv;

                     combined_lut_data->graphics_state_stack.Restore(native_device_context);

                     if (force_original_combined_lut_shaders)
                        native_device_context->PSSetShader(combined_lut_data->original_ps.get(), nullptr, 0);

                     SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaSettings);

                     // Match with every UE version
                     if (combined_lut_data->permutation.dimensions == UE::CombineLUT::Dimensions::Volume3D)
                        native_device_context->DrawInstanced(4, upgraded_combined_lut_size, 0, 0);
                     else
                        native_device_context->DrawIndexed(3, 6, 0);
                     Trace::CustomDraw(native_device_context, "Custom Tonemap LUT", 4 * upgraded_combined_lut_size);
                     Trace::Marker(native_device_context, "Custom Tonemap LUT PS", combined_lut_data->upgraded_lut_texture_rtv.get());

                     temp_state_stack.Restore(native_device_context);
                  }

                  combined_lut_data->pending_rebuild = false;
               }
            }
            else
            {
               combined_lut_data->pending_rebuild = false; // We upgrade the legacy path every frame as we don't always know when the source LUT has changed

               // Upgrade the LUT through a compute shader (we always use a compute shader for it, even if the game used a pixel shader)
               const auto shader_key = game_device_data.combined_lut_texture_is_3d ? CompileTimeStringHash("Upgrade Tonemap LUT 3D") : CompileTimeStringHash("Upgrade Tonemap LUT 2D");
               constexpr bool update_lut = true; // Disable to freeze the LUT
               if (device_data.native_compute_shaders[shader_key].get() != nullptr && update_lut)
               {
                  DrawStateStack<DrawStateStackType::Compute> compute_state_stack;
                  compute_state_stack.Cache(native_device_context, device_data.uav_max_count);

                  if (!updated_cbuffers)
                  {
                     constexpr bool do_safety_checks = false; // No need to check as we cache the states and restore them.
                     SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::compute, LumaConstantBufferType::LumaSettings, 0, 0, 0.f, 0.f, do_safety_checks);
                     SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::compute, LumaConstantBufferType::LumaData, 0, 0, 0.f, 0.f, do_safety_checks);
                  }

                  // Always set both on slot 0 for simplicity
                  native_device_context->CSSetShaderResources(0, 1, &(ID3D11ShaderResourceView* const&)(shader_resources[lut_srv_index].get())); // Input
                  // Upgrade directly at the upgraded size, the shader interpolates the game's LUT if it's smaller
                  ID3D11UnorderedAccessView* const upgrade_uav = combined_lut_data->upgraded_lut_texture_uav.get();
                  native_device_context->CSSetUnorderedAccessViews(0, 1, &upgrade_uav, nullptr); // Output

                  native_device_context->CSSetShader(device_data.native_compute_shaders[shader_key].get(), nullptr, 0);

                  // Interpolate the game's LUT if we are resampling (different in/out size)
                  ID3D11SamplerState* const sampler_state = (upgraded_combined_lut_size != game_device_data.combined_lut_size) ? device_data.sampler_state_linear.get() : device_data.sampler_state_point.get();
                  native_device_context->CSSetSamplers(0, 1, &sampler_state);

                  UINT width = upgraded_combined_lut_size * (game_device_data.combined_lut_texture_is_3d ? 1 : upgraded_combined_lut_size);
                  UINT height = upgraded_combined_lut_size;
                  UINT depth = game_device_data.combined_lut_texture_is_3d ? upgraded_combined_lut_size : 1;
                  UINT groupsX = (width + luma_combined_lut_upgrade_thread_size - 1) / luma_combined_lut_upgrade_thread_size;
                  UINT groupsY = (height + luma_combined_lut_upgrade_thread_size - 1) / luma_combined_lut_upgrade_thread_size;
                  UINT groupsZ = game_device_data.combined_lut_texture_is_3d ? ((depth + luma_combined_lut_upgrade_thread_size - 1) / luma_combined_lut_upgrade_thread_size) : 1;
                  native_device_context->Dispatch(groupsX, groupsY, groupsZ);
                  Trace::CustomDispatch(native_device_context, "Upgrade Tonemap LUT", groupsX, groupsY, groupsZ);
                  Trace::Marker(native_device_context, "Upgrade Tonemap LUT", combined_lut_data->upgraded_lut_texture_uav.get());

                  // Restore everything for extra safety (likely not needed!)
                  compute_state_stack.Restore(native_device_context);
               }

               // Restore SRVs
               if (is_compute_shader)
               {
                  native_device_context->CSSetShaderResources(0, 1, &(ID3D11ShaderResourceView* const&)(shader_resources[0].get()));
               }
               else
               {
                  //native_device_context->PSSetShaderResources(0, 1, &(ID3D11ShaderResourceView* const&)(shader_resources[0].get())); // TODO: delete? This seems unnecessary if we use CSs, given that we didn't change the PS state, nor there could be any conflict that cleared them
               }
            }

            // Set upgraded LUT
            if (use_legacy_hdr_local || !direct_combined_lut_upgrade)
            {
               if (is_compute_shader)
               {
                  native_device_context->CSSetShaderResources(lut_srv_index, 1, &(ID3D11ShaderResourceView* const&)(combined_lut_data->upgraded_lut_texture_srv.get()));
               }
               else
               {
                  native_device_context->PSSetShaderResources(lut_srv_index, 1, &(ID3D11ShaderResourceView* const&)(combined_lut_data->upgraded_lut_texture_srv.get()));
               }
            }

            game_device_data.upgraded_tonemap_active = true;

            return DrawOrDispatchOverrideType::None;
         }
      }

      shader_lock.lock(); // TODO: optimize (lock once at the top), or anyway split up and better filter the draw callsback
      bool is_taa = original_shader_hashes.Contains(shader_hashes_TAA);
      bool is_taa_candidate = !is_taa && original_shader_hashes.Contains(shader_hashes_TAA_Candidates);
      if (!is_taa && !is_taa_candidate)
         return DrawOrDispatchOverrideType::None;

      uint64_t shader_hash = is_compute_shader ? original_shader_hashes.compute_shaders[0] : original_shader_hashes.pixel_shaders[0];
      TAAShaderInfo taa_shader_info = {};
      {
         const auto info = taa_shader_candidate_info.find(shader_hash);
         if (info == taa_shader_candidate_info.end())
            return DrawOrDispatchOverrideType::None;
         taa_shader_info = info->second;
      }
      shader_lock.unlock();

#if ENABLE_SR
      if (is_taa_candidate && !taa_shader_info.found_all)
      {
         // verify it's really TAA by checking the SRV signatures, there should be 2 color textures, a depth texture(R32G8X24 or other depth stencil formats) and a velocity texture(unorm RG)
         // we can also check the sampler states, there should be point and linear filtering samplers (we can do this later)
         com_ptr<ID3D11ShaderResourceView> shader_resources[16];
         if (is_compute_shader)
            native_device_context->CSGetShaderResources(0, ARRAYSIZE(shader_resources), &shader_resources[0]);
         else
            native_device_context->PSGetShaderResources(0, ARRAYSIZE(shader_resources), &shader_resources[0]);
         size_t color_texture_count = 0;
         size_t depth_texture_count = 0;
         size_t velocity_texture_count = 0;
         for (size_t i = 0; i < ARRAYSIZE(shader_resources); i++)
         {
            if (shader_resources[i] == nullptr)
               continue;
            com_ptr<ID3D11Resource> resource;
            shader_resources[i]->GetResource(&resource);
            if (resource == nullptr)
               continue;
            D3D11_RESOURCE_DIMENSION res_type;
            resource->GetType(&res_type);
            if (res_type != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
               continue;
            com_ptr<ID3D11Texture2D> texture2d = (ID3D11Texture2D*)resource.get();
            D3D11_TEXTURE2D_DESC desc;
            texture2d->GetDesc(&desc);
            // check format
            float output_aspect_ratio = static_cast<float>(desc.Width) / static_cast<float>(desc.Height);
            float swapchain_aspect_ratio = device_data.render_resolution.x / device_data.render_resolution.y;

            if (std::fabs(output_aspect_ratio - swapchain_aspect_ratio) > FLT_EPSILON)
               continue;
            if (desc.Width < device_data.render_resolution.x || desc.Height < device_data.render_resolution.y)
               continue;

            switch (desc.Format)
            {
            case DXGI_FORMAT_R11G11B10_FLOAT:
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
               color_texture_count++;
               // assume lowest index is the main color texture
               if (taa_shader_info.source_texture_register == -1)
                  taa_shader_info.source_texture_register = (uint32_t)i;
               break;
            case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
            case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            case DXGI_FORMAT_R24G8_TYPELESS:
            case DXGI_FORMAT_R32G8X24_TYPELESS:
            case DXGI_FORMAT_D24_UNORM_S8_UINT:
            case DXGI_FORMAT_D16_UNORM:
               depth_texture_count++;
               if (taa_shader_info.depth_texture_register == -1)
                  taa_shader_info.depth_texture_register = (uint32_t)i;
               break;
            case DXGI_FORMAT_R16G16_UNORM:
            case DXGI_FORMAT_R16G16B16A16_UNORM:
               velocity_texture_count++;
               if (taa_shader_info.velocity_texture_register == -1)
                  taa_shader_info.velocity_texture_register = (uint32_t)i;
               break;
            default:
               break;
            }
         }
         // we should have at least 2 color textures, 1 depth texture and 1 velocity texture
         if (color_texture_count >= 2 && depth_texture_count >= 1 && velocity_texture_count >= 1)
         {
            is_taa = true;
            taa_shader_info.found_all = true;
            std::unique_lock taa_lock(s_mutex_shader_registration);
            taa_shader_candidate_info[shader_hash] = taa_shader_info;
            if (is_compute_shader)
               shader_hashes_TAA.compute_shaders.emplace(static_cast<unsigned long>(shader_hash));
            else
               shader_hashes_TAA.pixel_shaders.emplace(static_cast<unsigned long>(shader_hash));
            taa_lock.unlock();
            reshade::log::message(reshade::log::level::info, std::format("UE4: Detected UE4 TAA. Hash: 0x{:08X}", shader_hash).c_str());
         }
      }

      if (is_taa)
         game_device_data.drew_taa = true;

      // if we already drew SR this frame, copy dlss output to shader output (some games run different quality settings in the same frame?)
      if (is_taa && device_data.has_drawn_sr)
      {
         com_ptr<ID3D11RenderTargetView> render_target_views[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]; // There should only be 1 or 2
         com_ptr<ID3D11DepthStencilView> depth_stencil_view;
         com_ptr<ID3D11UnorderedAccessView> unordered_access_views[D3D11_PS_CS_UAV_REGISTER_COUNT];
         if (is_compute_shader)
            native_device_context->CSGetUnorderedAccessViews(0, ARRAYSIZE(unordered_access_views), &unordered_access_views[0]);
         else
            native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, &render_target_views[0], &depth_stencil_view);

         com_ptr<ID3D11ShaderResourceView> source_color_srv;
         if (is_compute_shader)
            native_device_context->CSGetShaderResources(taa_shader_info.source_texture_register, 1, &source_color_srv);
         else
            native_device_context->PSGetShaderResources(taa_shader_info.source_texture_register, 1, &source_color_srv);
         com_ptr<ID3D11Resource> source_color;
         if (source_color_srv)
            source_color_srv->GetResource(&source_color);

         com_ptr<ID3D11Resource> output_color_resource;

         if (is_compute_shader && unordered_access_views[0])
            unordered_access_views[0]->GetResource(&output_color_resource);
         else if (!is_compute_shader && render_target_views[0])
            render_target_views[0]->GetResource(&output_color_resource);

         com_ptr<ID3D11Texture2D> output_color;
         if (output_color_resource)
            output_color_resource->QueryInterface(&output_color);
         // Only TAA passes of the same view can re-use the SR output, any other one runs natively
         if (!output_color.get() || !game_device_data.sr_drawn_output.get() || source_color.get() != game_device_data.sr_drawn_source.get())
            return DrawOrDispatchOverrideType::None;
         D3D11_TEXTURE2D_DESC output_texture_desc, sr_output_texture_desc;
         output_color->GetDesc(&output_texture_desc);
         game_device_data.sr_drawn_output->GetDesc(&sr_output_texture_desc);
         if (output_texture_desc.Format != sr_output_texture_desc.Format || GetSROutputSize(native_device_context, game_device_data, is_compute_shader, taa_shader_info, output_texture_desc) != game_device_data.sr_drawn_size)
            return DrawOrDispatchOverrideType::None;
         CopySROutput(native_device_context, output_color.get(), game_device_data.sr_drawn_output.get(), game_device_data.sr_drawn_size);
         return DrawOrDispatchOverrideType::Skip;
      }

      if (is_taa && device_data.sr_type != SR::Type::None && !device_data.sr_suppressed)
      {
         device_data.taa_detected = true;
         if (is_compute_shader ? !device_data.native_compute_shaders[CompileTimeStringHash("Decode MVs CS")]
                               : !device_data.native_pixel_shaders[CompileTimeStringHash("Decode MVs PS")])
         {
            device_data.force_reset_sr = true;
            return DrawOrDispatchOverrideType::None;
         }
         com_ptr<ID3D11ShaderResourceView> shader_resources[16];

         if (is_compute_shader)
            native_device_context->CSGetShaderResources(0, ARRAYSIZE(shader_resources), &shader_resources[0]);
         else
            native_device_context->PSGetShaderResources(0, ARRAYSIZE(shader_resources), &shader_resources[0]);

         com_ptr<ID3D11RenderTargetView> render_target_views[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]; // There should only be 1 or 2
         com_ptr<ID3D11DepthStencilView> depth_stencil_view;
         com_ptr<ID3D11UnorderedAccessView> unordered_access_views[D3D11_PS_CS_UAV_REGISTER_COUNT];
         if (is_compute_shader)
            native_device_context->CSGetUnorderedAccessViews(0, ARRAYSIZE(unordered_access_views), &unordered_access_views[0]);
         else
            native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, &render_target_views[0], &depth_stencil_view);
         if (global_cb_info.size == 0)
         {
            // The first time we run TAA, we can get the global cbuffer size now
            // we can then use this to detect the cbuffer in the CPU during OnMapBufferRegion and OnUnmapBufferRegion hooks
            // Buffers are seemengly pooled and cycled in UE so we can't just match them by pointers
            com_ptr<ID3D11Buffer> global_cbuffer;
            if (is_compute_shader)
               native_device_context->CSGetConstantBuffers(taa_shader_info.global_buffer_register_index, 1, &global_cbuffer);
            else
               native_device_context->PSGetConstantBuffers(taa_shader_info.global_buffer_register_index, 1, &global_cbuffer);
            ASSERT_ONCE(global_cbuffer != nullptr);
            D3D11_BUFFER_DESC global_cbuffer_desc;
            global_cbuffer->GetDesc(&global_cbuffer_desc);
            global_cb_info.size = global_cbuffer_desc.ByteWidth;

            // Skip this draw call, we will run DLSS next frame after we detected the global cbuffer on the CPU (if necessary, we could extract the data from the cbuffer already in DX11, though that's slow and for now we just wait 1 frame)
            return DrawOrDispatchOverrideType::None;
         }
         const bool dlss_inputs_valid = shader_resources[taa_shader_info.source_texture_register] &&
            shader_resources[taa_shader_info.depth_texture_register] && shader_resources[taa_shader_info.velocity_texture_register] &&
            (is_compute_shader ? unordered_access_views[0].get() != nullptr : render_target_views[0].get() != nullptr);
         ASSERT_ONCE(dlss_inputs_valid);
         if (dlss_inputs_valid)
         {
            if (game_device_data.found_per_view_globals.load() == false)
               return DrawOrDispatchOverrideType::None;
            auto* sr_instance_data = device_data.GetSRInstanceData();
            ASSERT_ONCE(sr_instance_data);
            if (!sr_instance_data) return DrawOrDispatchOverrideType::None;

            com_ptr<ID3D11Resource> output_color_resource;
            if (is_compute_shader)
               unordered_access_views[0]->GetResource(&output_color_resource);
            else
               render_target_views[0]->GetResource(&output_color_resource);
            com_ptr<ID3D11Texture2D> output_color;
            HRESULT hr = output_color_resource->QueryInterface(&output_color);
            ASSERT_ONCE(SUCCEEDED(hr));
            if (FAILED(hr)) return DrawOrDispatchOverrideType::None;

            D3D11_TEXTURE2D_DESC taa_output_texture_desc;
            output_color->GetDesc(&taa_output_texture_desc);

            if (taa_output_texture_desc.Width != device_data.render_resolution.x || taa_output_texture_desc.Height != device_data.render_resolution.y)
            {
               float output_aspect_ratio = static_cast<float>(taa_output_texture_desc.Width) / static_cast<float>(taa_output_texture_desc.Height);
               float swapchain_aspect_ratio = device_data.render_resolution.x / device_data.render_resolution.y;

               if (std::fabs(output_aspect_ratio - swapchain_aspect_ratio) > FLT_EPSILON)
               {
                  device_data.force_reset_sr = true;
                  return DrawOrDispatchOverrideType::None;
               }
            }

            D3D11_VIEWPORT viewport;
            uint32_t num_viewports = 1;
            native_device_context->RSGetViewports(&num_viewports, &viewport);
            // game_device_data.viewport_rect         = {viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height};
            // game_device_data.render_resolution     = {(float)taa_output_texture_desc.Width, (float)taa_output_texture_desc.Height, 1.0f / (float)taa_output_texture_desc.Width, 1.0f / (float)taa_output_texture_desc.Height};
            device_data.sr_render_resolution_scale = 1.0f; // DLAA only

            const uint2 sr_output_size = GetSROutputSize(native_device_context, game_device_data, is_compute_shader, taa_shader_info, taa_output_texture_desc);
            const bool sr_output_is_partial = sr_output_size != uint2{taa_output_texture_desc.Width, taa_output_texture_desc.Height}; // SR then writes into a copy of the output area

            SR::SettingsData settings_data;
            settings_data.output_width = sr_output_size.x;
            settings_data.output_height = sr_output_size.y;
            settings_data.render_width = UINT(game_device_data.render_resolution.x);
            settings_data.render_height = UINT(game_device_data.render_resolution.y);
            settings_data.dynamic_resolution = true;
            settings_data.hdr = true; // Unreal Engine does DLSS before tonemapping, in HDR linear space
            settings_data.inverted_depth = true;
            settings_data.mvs_jittered = false;
            settings_data.auto_exposure = sr_auto_exposure; // Unreal Engine does TAA before tonemapping
            settings_data.render_preset = dlss_render_preset;
            settings_data.mvs_x_scale = 1.0f;
            settings_data.mvs_y_scale = 1.0f;
            const bool sr_output_supported = sr_output_size.x >= sr_instance_data->min_resolution && sr_output_size.y >= sr_instance_data->min_resolution;
            // DLSS already skips unchanged settings for the current instance and context.
            const bool sr_settings_updated = sr_output_supported && sr_implementations[device_data.sr_type]->UpdateSettings(sr_instance_data, native_device_context, settings_data);

            constexpr bool dlss_use_native_uav = true;
            bool dlss_output_supports_uav = dlss_use_native_uav && (taa_output_texture_desc.BindFlags & D3D11_BIND_UNORDERED_ACCESS) != 0 && !sr_output_is_partial;

            bool skip_dlss = !sr_settings_updated;
            bool dlss_output_changed = false;
            // Create a copy that supports Unordered Access if it wasn't already supported
            if (!dlss_output_supports_uav)
            {
               D3D11_TEXTURE2D_DESC dlss_output_texture_desc = taa_output_texture_desc;
               dlss_output_texture_desc.Width = sr_output_size.x;
               dlss_output_texture_desc.Height = sr_output_size.y;
               dlss_output_texture_desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;

               if (device_data.sr_output_color.get())
               {
                  D3D11_TEXTURE2D_DESC prev_dlss_output_texture_desc;
                  device_data.sr_output_color->GetDesc(&prev_dlss_output_texture_desc);
                  dlss_output_changed = prev_dlss_output_texture_desc.Width != dlss_output_texture_desc.Width || prev_dlss_output_texture_desc.Height != dlss_output_texture_desc.Height || prev_dlss_output_texture_desc.Format != dlss_output_texture_desc.Format;
               }
               if (!device_data.sr_output_color.get() || dlss_output_changed)
               {
                  device_data.sr_output_color = nullptr; // Make sure we discard the previous one
                  hr = native_device->CreateTexture2D(&dlss_output_texture_desc, nullptr, &device_data.sr_output_color);
                  ASSERT_ONCE(SUCCEEDED(hr));
               }
               // Texture creation failed, we can't proceed with DLSS
               if (!device_data.sr_output_color.get())
               {
                  skip_dlss = true;
               }
            }
            else
            {
               ASSERT_ONCE(device_data.sr_output_color == nullptr);
               device_data.sr_output_color = output_color;
            }
            if (!skip_dlss)
            {
               game_device_data.sr_source_color = nullptr;
               shader_resources[taa_shader_info.source_texture_register]->GetResource(&game_device_data.sr_source_color);
               {
                  game_device_data.depth_buffer = nullptr;
                  shader_resources[taa_shader_info.depth_texture_register]->GetResource(&game_device_data.depth_buffer);
                  com_ptr<ID3D11Resource> object_velocity;
                  shader_resources[taa_shader_info.velocity_texture_register]->GetResource(&object_velocity);

                  if (!AreResourcesEqual(object_velocity.get(), game_device_data.sr_motion_vectors.get(), false /*check_format*/))
                  {
                     com_ptr<ID3D11Texture2D> object_velocity_texture;
                     hr = object_velocity->QueryInterface(&object_velocity_texture);
                     ASSERT_ONCE(SUCCEEDED(hr));
                     if (FAILED(hr))
                     {
                        game_device_data.depth_buffer = nullptr;
                        game_device_data.sr_source_color = nullptr;
                        if (dlss_output_supports_uav) device_data.sr_output_color = nullptr;
                        return DrawOrDispatchOverrideType::None;
                     }
                     D3D11_TEXTURE2D_DESC object_velocity_texture_desc;
                     object_velocity_texture->GetDesc(&object_velocity_texture_desc);
                     ASSERT_ONCE((object_velocity_texture_desc.BindFlags & D3D11_BIND_RENDER_TARGET) == D3D11_BIND_RENDER_TARGET);
#if 1 // Use the higher quality for MVs, the game's one were R16G16F. This has a ~1% cost on performance but helps with reducing shimmering on fine lines (stright lines looking segmented, like Bart's hair or Shark's teeth) when the camera is moving in a linear fashion.
                     object_velocity_texture_desc.Format = DXGI_FORMAT_R32G32_FLOAT;
#else // Note: for FF7, 16bit might be enough, to be tried and compared, but the extra precision won't hurt
                     object_velocity_texture_desc.Format = DXGI_FORMAT_R16G16_FLOAT;
#endif
                     if (is_compute_shader)
                     {
                        object_velocity_texture_desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
                        object_velocity_texture_desc.BindFlags &= ~D3D11_BIND_RENDER_TARGET;
                        game_device_data.sr_motion_vectors_uav = nullptr; // Make sure we discard the previous one
                        game_device_data.sr_motion_vectors = nullptr;     // Make sure we discard the previous one
                        hr = native_device->CreateTexture2D(&object_velocity_texture_desc, nullptr, &game_device_data.sr_motion_vectors);
                        ASSERT_ONCE(SUCCEEDED(hr));
                        if (SUCCEEDED(hr))
                        {
                           hr = native_device->CreateUnorderedAccessView(game_device_data.sr_motion_vectors.get(), nullptr, &game_device_data.sr_motion_vectors_uav);
                           ASSERT_ONCE(SUCCEEDED(hr));
                        }
                     }
                     else
                     {
                        game_device_data.sr_motion_vectors_rtv = nullptr; // Make sure we discard the previous one
                        game_device_data.sr_motion_vectors = nullptr;     // Make sure we discard the previous one
                        hr = native_device->CreateTexture2D(&object_velocity_texture_desc, nullptr, &game_device_data.sr_motion_vectors);
                        ASSERT_ONCE(SUCCEEDED(hr));
                        if (SUCCEEDED(hr))
                        {
                           hr = native_device->CreateRenderTargetView(game_device_data.sr_motion_vectors.get(), nullptr, &game_device_data.sr_motion_vectors_rtv);
                           ASSERT_ONCE(SUCCEEDED(hr));
                        }
                     }
                  }
               }

               if (taa_shader_info.has_multiple_render_targets)
               {
                  // Call original draw to populate all render targets then replace the first one later with DLSS output
                  if (original_draw_dispatch_func && *original_draw_dispatch_func)
                  {
                     (*original_draw_dispatch_func)();
                  }
               }

               DrawStateStack<DrawStateStackType::FullGraphics> draw_state_stack;
               DrawStateStack<DrawStateStackType::Compute> compute_state_stack;
               // We don't actually replace the shaders with the classic luma shader swapping feature, so we need to set the CBs manually
               draw_state_stack.Cache(native_device_context, device_data.uav_max_count);
               compute_state_stack.Cache(native_device_context, device_data.uav_max_count);

               if (!updated_cbuffers)
               {
                  constexpr bool do_safety_checks = false; // No need to check as we cache the states and restore them.
                  SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings, 0, 0, 0.f, 0.f, do_safety_checks);
                  SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData, 0, 0, 0.f, 0.f, do_safety_checks);
               }

               DecodeMotionVectors(is_compute_shader, native_device_context, device_data, taa_shader_info);
               ID3D11RenderTargetView* const* rtvs_const = (ID3D11RenderTargetView**)std::addressof(render_target_views[0]);
               native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs_const, depth_stencil_view.get());
               // UE4 seems to skip taa on the first frame after a camera cut.
               bool reset_sr = device_data.force_reset_sr || dlss_output_changed || game_device_data.camera_cut;
               device_data.force_reset_sr = false;

               SR::SuperResolutionImpl::DrawData draw_data;
               draw_data.source_color = game_device_data.sr_source_color.get();
               draw_data.output_color = device_data.sr_output_color.get();
               draw_data.motion_vectors = game_device_data.sr_motion_vectors.get();
               draw_data.depth_buffer = game_device_data.depth_buffer.get();
               draw_data.pre_exposure = 0.0f; // automatic exposure
               draw_data.fsr_velocity_factor = fsr_zero_velocity_factor ? 0.f : 1.f;
               draw_data.jitter_x = game_device_data.jitter.x * settings_data.render_width * 0.5f;
               draw_data.jitter_y = game_device_data.jitter.y * settings_data.render_height * -0.5f;
               draw_data.reset = reset_sr;
               draw_data.render_width = settings_data.render_width;
               draw_data.render_height = settings_data.render_height;
               draw_data.near_plane = game_device_data.near_plane / 100.0f;
               draw_data.far_plane = FLT_MAX; // TODO: made up values
               draw_data.vert_fov = game_device_data.fov_y;

               bool dlss_succeeded = sr_implementations[device_data.sr_type]->Draw(sr_instance_data, native_device_context, draw_data);
               draw_state_stack.Restore(native_device_context);
               compute_state_stack.Restore(native_device_context);
               if (dlss_succeeded)
               {
                  device_data.has_drawn_sr = true;
               }
               game_device_data.camera_cut = false;
               game_device_data.depth_buffer = nullptr;

               // Restore the previous state

               if (device_data.has_drawn_sr)
               {
                  CopySROutput(native_device_context, output_color.get(), device_data.sr_output_color.get(), sr_output_size); // DX11 doesn't need barriers
                  game_device_data.sr_drawn_source = game_device_data.sr_source_color;
                  game_device_data.sr_drawn_output = device_data.sr_output_color;
                  game_device_data.sr_drawn_size = sr_output_size;
                  if (dlss_output_supports_uav)
                  {
                     device_data.sr_output_color = nullptr;
                  }
                  game_device_data.sr_source_color = nullptr;

                  return DrawOrDispatchOverrideType::Replaced;
               }
               else
               {
                  game_device_data.sr_source_color = nullptr;
                  // ASSERT_ONCE(false);
                  // cb_luma_global_settings.SRType = 0;
                  // device_data.cb_luma_global_settings_dirty = true;
                  // device_data.sr_suppressed = true;
                  device_data.force_reset_sr = true;
               }
            }
            if (dlss_output_supports_uav)
            {
               device_data.sr_output_color = nullptr;
            }
         }
      }
#endif // ENABLE_SR
      return DrawOrDispatchOverrideType::None;
   }

   void OnNativeShadersRecreated(DeviceData& device_data, const std::vector<NativeShaderReplacementData>& replacements) override
   {
      if (!device_data.game) return;
      auto& game_device_data = GetGameDeviceData(device_data);
      // The combined LUTs draw states cache their replacement shader, swap them to the recompiled ones and rebuild them
      const std::unique_lock lock(game_device_data.combined_luts_mutex);
      for (auto& [resource, combined_lut] : game_device_data.combined_luts)
      {
         for (const auto& replacement : replacements)
         {
            if (!replacement.old_shader) continue;
            if (combined_lut.compute_state_stack.IsValid() && combined_lut.compute_state_stack.state->cs.get() == replacement.old_shader)
            {
               combined_lut.compute_state_stack.state->cs = static_cast<ID3D11ComputeShader*>(replacement.new_shader);
               combined_lut.pending_rebuild = true;
            }
            if (combined_lut.graphics_state_stack.IsValid() && combined_lut.graphics_state_stack.state->ps.get() == replacement.old_shader)
            {
               combined_lut.graphics_state_stack.state->ps = static_cast<ID3D11PixelShader*>(replacement.new_shader);
               combined_lut.pending_rebuild = true;
            }
         }
      }
   }

   DrawOrDispatchOverrideType OnDrawOrDispatchCustomPipeline(ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, std::function<void()>* original_draw_dispatch_func) override
   {
#if LUMA_HAS_RECIPE_PROVIDERS
      // The pixel shaders that had their output clamp removed only use the patched version after the tonemapper.
      // If we have multiple patches applied, use the patched shader even before tonemap, it's unlikely to cause issues.
      const auto& patch_data = cmd_list_data.custom_pixel_pipeline.patch_data;
      if (remove_post_tonemap_output_clamps && cmd_list_data.pipeline_state_has_custom_pixel_shader && patch_data && patch_data->recipe_results.size() == 1 && patch_data->native_pipeline_clone)
      {
         // This recipe implies a pixel shader.
         const bool removed_output_clamp = std::any_of(patch_data->recipe_results.begin(), patch_data->recipe_results.end(), [](const auto& result) { return result && result->identity == post_tonemap_output_clamp_recipe; });
         if (removed_output_clamp)
         {
            auto& game_device_data = GetGameDeviceData(device_data);
            Shader::PipelineVariant pipeline_variant = Shader::PipelineVariant::Original;
            if (hdr_enabled && game_device_data.drew_tonemapper)
            {
#if 1  // TODO: split screen games like "It Takes Two" need this per player viewport. We could check for example if the RTV (or SRV) is the tonemapper output texture, or the swapchain. Materials make their own pp texture if more than 1 run in a row. FXAA/SMAA can also run in between!
               // Check this first as it's the most likely, any post process material that runs after tonemapping and is last, generally writes on the swapchain, with only UI (or a second player viewport) being after
               if (IsDrawingOnSwapChain(device_data.native_device, native_device_context, device_data, reshade::api::shader_stage::pixel))
               {
                  pipeline_variant = Shader::PipelineVariant::Custom;
               }
               else
               {
                  constexpr size_t srv_count = 12; // Unlikely to ever need more. Usually the scene is the first one too. // TODO: test if that's guaranteed.
                  com_ptr<ID3D11ShaderResourceView> shader_resources[srv_count];
                  native_device_context->PSGetShaderResources(0, srv_count, &shader_resources[0]);
                  std::unique_lock combined_luts_lock(game_device_data.combined_luts_mutex);
                  for (auto& [resource, combined_lut] : game_device_data.combined_luts)
                  {
                     if (combined_lut.is_main_scene && combined_lut.tonemapper_texture)
                     {
                        for (size_t i = 0; i < srv_count; i++)
                        {
                           if (shader_resources[i] == nullptr)
                              continue;

                           com_ptr<ID3D11Resource> resource;
                           shader_resources[i]->GetResource(&resource);

                           if (combined_lut.tonemapper_texture == resource || Containers::Contains(combined_lut.post_process_textures, resource))
                           {
                              pipeline_variant = Shader::PipelineVariant::Custom;

                              // Add all render targets to the chain of pp materials, there should only be 1 texture, or two at max, where it will ping pong
                              com_ptr<ID3D11RenderTargetView> rtv;
                              native_device_context->OMGetRenderTargets(1, &rtv, nullptr);
                              if (rtv)
                              {
                                 com_ptr<ID3D11Resource> rt_resource;
                                 rtv->GetResource(&rt_resource);
                                 if (rt_resource && combined_lut.tonemapper_texture != rt_resource && !Containers::Contains(combined_lut.post_process_textures, rt_resource))
                                 {
                                    combined_lut.post_process_textures.push_back(rt_resource);
                                 }
                              }

                              break;
                           }
                        }
                        if (pipeline_variant == Shader::PipelineVariant::Custom)
                           break;
                     }
                  }
               }
#else
               pipeline_variant = Shader::PipelineVariant::Custom;
#endif
            }
            Shader::UsePipelineVariant(cmd_list_data, native_device_context, reshade::api::shader_stage::pixel, pipeline_variant);
         }
      }
#endif
      return DrawOrDispatchOverrideType::None;
   }

   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      game_device_data.drew_tonemapper = false;
      // Compile the combined LUT permutations registered after boot. Unchanged shaders are skipped, and the new native ones are created on the device.
      // Wait for the boot compilation to finish, as it might have missed them.
      if (combined_lut_permutations_pending && !thread_auto_compiling_running && combined_lut_permutations_pending.exchange(false))
      {
         CompileCustomShaders(&device_data);
      }
      game_device_data.found_per_view_globals = false;
      game_device_data.camera_cut = !device_data.taa_detected && !device_data.has_drawn_sr && !device_data.force_reset_sr;
      device_data.has_drawn_sr = false;
#if ENABLE_SR
      game_device_data.sr_drawn_source = nullptr;
      game_device_data.sr_drawn_output = nullptr;
      game_device_data.depth_buffer = nullptr;
#endif
      game_device_data.jitter = {0.0f, 0.0f};

      UE::CameraHook::Update(engine_version, game_info.id);
      UE::GameSpeedHook::Update();

      // This is only safe during present as it changes cvars
#if ENABLE_SR
      const bool has_aa = game_device_data.drew_taa.exchange(false) || (device_data.sr_type != SR::Type::None && !device_data.sr_suppressed);
#else
      // TAA isn't tracked without SR, rely on the AA cvars only
      const bool has_aa = false;
#endif
      UE::ConsoleVariables::Update(engine_version.value, device_data.output_resolution.y > 0 ? double(device_data.output_resolution.x) / double(device_data.output_resolution.y) : 0.0, has_aa);

      // Re-fresh the LUT size every frame, just in case, and also disable it in case luma was currently off, which can happen during development.
      uint32_t target_combined_lut_size = upgraded_combined_lut_size;
#if LUMA_PATCH_SYNC_MODE_CLONE // If this is enabled, it means that when we disable custom shaders, we'd also unload the live patched ones, which contained the fix to support upgraded lut sizes
      // Up to 5.1 the LUT size CVar wasn't followed by the shaders, so unless we have LUT shaders enabled, we can't allow the cvar to change from the default value (hardcoded in shaders)
      if (!UE::CombineLUT::IsShaderLUTSizeVariable(engine_version.value) && (!custom_shaders_enabled || !allow_patches || patches_unloaded))
      {
         target_combined_lut_size = UE::CombineLUT::OriginalLUTSize;
      }
#endif
      if (HasCombinedLUTUpgrade(UE::CombineLUT::Upgrades::ImprovePrecision) && UE::ConsoleVariables::SetLUTSize(engine_version.value, target_combined_lut_size))
      {
         game_device_data.combined_lut_size = target_combined_lut_size;
      }

      {
         std::unique_lock combined_luts_lock(game_device_data.combined_luts_mutex);
         // These are only valid within the frame
         for (auto& [resource, combined_lut] : game_device_data.combined_luts)
         {
            combined_lut.is_main_scene = false;
            combined_lut.tonemapper_texture = nullptr;
            combined_lut.post_process_textures.clear();
         }
      }

      if (device_data.primary_command_list_data && hdr_enabled)
      {
         // Stop the next frame from doing indirect upgrades until the tonemapper's output
         device_data.primary_command_list_data->enable_chain_indirect_texture_format_upgrades = (uint)ChainTextureFormatUpgradesType::DirectDependencies;
      }
   }

   void CleanExtraSRResources(DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      game_device_data.sr_motion_vectors = nullptr;
      game_device_data.sr_motion_vectors_rtv = nullptr;
      game_device_data.sr_motion_vectors_uav = nullptr;
      game_device_data.sr_source_color = nullptr;
      game_device_data.depth_buffer = nullptr;
      game_device_data.sr_settings_data = nullptr;
      game_device_data.sr_draw_data = nullptr;
      game_device_data.sr_drawn_source = nullptr;
      game_device_data.sr_drawn_output = nullptr;
   }

   void UpdateLumaInstanceDataCB(CB::LumaInstanceDataPadded& data, CommandListData& cmd_list_data, DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      data.GameData.ViewportRect = game_device_data.viewport_rect;
      data.GameData.RenderResolution = game_device_data.render_resolution;
      data.GameData.ClipToPrevClip = game_device_data.clip_to_prev_clip_matrix;
      data.GameData.JitterOffset.x = game_device_data.jitter.x;
      data.GameData.JitterOffset.y = game_device_data.jitter.y;
      {
         const std::shared_lock lock(s_mutex_shader_registration);
         data.GameData.ClipToPrevClipIndex = global_cb_info.clip_to_prev_clip_start_index;
      }
   }

   void PrintImGuiAbout() override
   {
      ImGui::PushTextWrapPos(0.0f);
      ImGui::Text("Luma for \"Unreal Engine\" is developed by Izueh and Pumbo and is free for non-commercial use.\n"
                  "It adds HDR to SDR games and can replace Unreal Engine's TAA with DLSS, DLAA, FSR or XeSS.\n"
                  "If you enjoy it, consider donating to any of the contributors.");
      ImGui::NewLine();
      ImGui::Text("HDR technology by Filippo Tarpini (Pumbo), Gamma Studios.\n"
                  "Gamma Studios specializes in professional HDR implementation, color grading and rendering improvements for commercial games.");
      ImGui::PopTextWrapPos();
      if (ImGui::Button("Professional work and inquiries"))
      {
         ShellExecuteA(nullptr, "open", "https://gammastudios.tech/", nullptr, nullptr, SW_SHOWNORMAL);
      }

      ImGui::NewLine();

      const auto button_color = ImGui::GetStyleColorVec4(ImGuiCol_Button);
      const auto button_hovered_color = ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered);
      const auto button_active_color = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);

      ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(30, 136, 124, 255));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(17, 149, 134, 255));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(57, 133, 111, 255));
      static const std::string donation_link_izueh = std::string("Buy Izueh a Coffee on ko-fi ") + std::string(ICON_FK_OK);
      if (ImGui::Button(donation_link_izueh.c_str()))
      {
         system("start https://ko-fi.com/izueh");
      }
      ImGui::PopStyleColor(3);
      ImGui::NewLine();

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
                  "\nIzueh"
                  "\nPumbo"

                  "\n\nThird Party:"
                  "\nReShade"
                  "\nImGui"
                  "");

      ImGui::NewLine();
      // Required by the Unreal Engine EULA, for the shaders modified from Unreal Engine source code
      ImGui::PushTextWrapPos(0.0f);
      ImGui::Text("Luma for \"Unreal Engine\" uses Unreal\xC2\xAE Engine. Unreal\xC2\xAE is a trademark or registered trademark of Epic Games, Inc. in the United States of America and elsewhere.\n"
                  "Unreal\xC2\xAE Engine, Copyright 1998 - %s, Epic Games, Inc. All rights reserved.",
         __DATE__ + 7); // The build year
      ImGui::PopTextWrapPos();
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      reshade::api::effect_runtime* runtime = nullptr;

      ImGui::NewLine();

      ImGui::Text("Unreal Engine Version: %u.%u", unsigned(engine_version.major), unsigned(engine_version.minor));
      if (post_process_engine_version.value != engine_version.value)
         ImGui::Text("Unreal Engine Post Process Version: %u.%u", unsigned(post_process_engine_version.major), unsigned(post_process_engine_version.minor));
      ImGui::Text("Detected Game: %s", game_info.title);
      ImGui::NewLine();

      if (ImGui::Checkbox("Enable Luma HDR", &next_boot_enable_hdr))
      {
         reshade::set_config_value(runtime, NAME, "EnableHDR", next_boot_enable_hdr);
#if DEVELOPMENT || TEST // TODO: change it all to a runtime toggle when we add HDR10 support, and change color space on the swapchain. For now, we allow to toggle at runtime for dev. Note: this can create inconsistencies if the original shaders aren't patched properly (detection might fail in some versions?).
         hdr_enabled = enable_hdr && next_boot_enable_hdr;
#endif
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
      {
         ImGui::SetTooltip("Enables Luma's Unreal Engine HDR remastering. It works in the majority of games out of the box.\nIf the game already supported HDR, make sure to turn it off in the settings.\n\nRequires a restart to apply.");
      }
      // Print a check/warning if it's active or not active
      if (hdr_enabled)
      {
         ImGui::SameLine();
         ImGui::PushID("HDR Active");
         ImGui::BeginDisabled();
         ImGui::SmallButton(game_device_data.upgraded_tonemap_active ? ICON_FK_OK : ICON_FK_WARNING);
         ImGui::EndDisabled();
         ImGui::PopID();
      }

      // TODO: move reset to "post imgui" callback otherwise it only triggers with imgui is open
      game_device_data.upgraded_tonemap_active = false;

      // In case we changed any calibration settings etc
      bool force_rebuild_combined_lut = device_data.cb_luma_global_settings_dirty;

      bool can_use_legacy_hdr = !(cb_luma_global_settings.DisplayMode == DisplayModeType::SDR || cb_luma_global_settings.DisplayMode == DisplayModeType::SDRInHDR) && (!post_process_engine_version.IsKnown() || post_process_engine_version.value >= 408);

      if (hdr_enabled && can_use_legacy_hdr)
      {
         if (ImGui::Checkbox("Use Legacy HDR", &use_legacy_hdr))
         {
            reshade::set_config_value(runtime, NAME, "UseLegacyHDR", use_legacy_hdr);

            const bool had_default_hdr_parameters =
               cb_luma_global_settings.GameSettings.HDRHighlightsHuePreservation == cb_default_game_settings.HDRHighlightsHuePreservation &&
               cb_luma_global_settings.GameSettings.HDRHighlightsChrominancePreservation == cb_default_game_settings.HDRHighlightsChrominancePreservation;

            if (use_legacy_hdr)
            {
               cb_default_game_settings.HDRHighlightsHuePreservation = 0.667f;
               cb_default_game_settings.HDRHighlightsChrominancePreservation = 0.333f;
            }
            else
            {
               cb_default_game_settings.HDRHighlightsHuePreservation = 0.4f;
               cb_default_game_settings.HDRHighlightsChrominancePreservation = 0.2f;
            }

            // If they were at the other default, swap them instantly
            if (had_default_hdr_parameters)
            {
               cb_luma_global_settings.GameSettings.HDRHighlightsHuePreservation = cb_default_game_settings.HDRHighlightsHuePreservation;
               cb_luma_global_settings.GameSettings.HDRHighlightsChrominancePreservation = cb_default_game_settings.HDRHighlightsChrominancePreservation;
               reshade::set_config_value(runtime, NAME, "HDRHighlightsHuePreservation", cb_luma_global_settings.GameSettings.HDRHighlightsHuePreservation);
               reshade::set_config_value(runtime, NAME, "HDRHighlightsChrominancePreservation", cb_luma_global_settings.GameSettings.HDRHighlightsChrominancePreservation);
            }

            force_rebuild_combined_lut = true;
         }
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Fallback on the old method of adding HDR.");
      }

      // No point in using the legacy HDR upgrade path if we are in SDR. It'd add nothing.
      if (!can_use_legacy_hdr)
      {
         use_legacy_hdr = false;
      }

      if (hdr_enabled)
      {
#if DEVELOPMENT || TEST
         if (!use_legacy_hdr)
         {
            if (ImGui::Checkbox("Force Original Combined LUT Shaders", &force_original_combined_lut_shaders))
            {
               // For some reason it can get stuck if we don't clear the array
               std::unique_lock combined_luts_lock(game_device_data.combined_luts_mutex);
               game_device_data.combined_luts.clear();
            }
            if (!inline_combined_lut_upgrade && !force_combined_lut_compute_shader_upgrade && ImGui::Checkbox("Direct Combined LUT Upgrade", &direct_combined_lut_upgrade))
            {
               // Needs their Views to be cleared as we don't cache the states for both settings cases
               std::unique_lock combined_luts_lock(game_device_data.combined_luts_mutex);
               game_device_data.combined_luts.clear();
            }
#if 0 // Cannot be toggled at runtime as init permutations currently depend on them
            if (ImGui::Checkbox("Inline Combined LUT Upgrade", &inline_combined_lut_upgrade))
            {
               std::unique_lock combined_luts_lock(game_device_data.combined_luts_mutex);
               game_device_data.combined_luts.clear();
            }
            if (!inline_combined_lut_upgrade && ImGui::Checkbox("Force Compute Shader Combined LUT Upgraded", &force_combined_lut_compute_shader_upgrade))
               force_rebuild_combined_lut = true;
#endif
            if (!inline_combined_lut_upgrade && ImGui::Button("Reset Combined LUT Upgrades"))
            {
               std::unique_lock combined_luts_lock(game_device_data.combined_luts_mutex);
               game_device_data.combined_luts.clear();
            }
            if (!ShouldInlineCombinedLUTUpgrade() && post_process_engine_version.value >= 503)
            {
               ImGui::Checkbox("Auto Rebuild Combined LUT", &auto_rebuild_combined_lut); // TODO: link this to the LUT redraw per frame cvar or fully separate them
            }
         }
#endif

         if (!use_legacy_hdr || GetShaderDefineCompiledNumericalValue(char_ptr_crc32("LEGACY_HDR_TONEMAP_TYPE")) == 2)
         {
            if (ImGui::SliderFloat("Highlights Hue Preservation", &cb_luma_global_settings.GameSettings.HDRHighlightsHuePreservation, 0.f, 1.f))
            {
               reshade::set_config_value(runtime, NAME, "HDRHighlightsHuePreservation", cb_luma_global_settings.GameSettings.HDRHighlightsHuePreservation);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
               ImGui::SetTooltip("The higher the value, the more we preserve the original (SDR) highlights hue (ELI5: color), which depending on the game, might often be distorted for HDR.");
            }
            DrawResetButton(cb_luma_global_settings.GameSettings.HDRHighlightsHuePreservation, cb_default_game_settings.HDRHighlightsHuePreservation, "HDRHighlightsHuePreservation", runtime);

            if (ImGui::SliderFloat("Highlights Chrominance Preservation", &cb_luma_global_settings.GameSettings.HDRHighlightsChrominancePreservation, 0.f, 1.f))
            {
               reshade::set_config_value(runtime, NAME, "HDRHighlightsChrominancePreservation", cb_luma_global_settings.GameSettings.HDRHighlightsChrominancePreservation);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
               ImGui::SetTooltip("The higher the value, the more we preserve the original (SDR) highlights chrominance (ELI5: saturation), which depending on the game, might often be overly desaturated for HDR.");
            }
            DrawResetButton(cb_luma_global_settings.GameSettings.HDRHighlightsChrominancePreservation, cb_default_game_settings.HDRHighlightsChrominancePreservation, "HDRHighlightsChrominancePreservation", runtime);
         }

         if (ImGui::SliderFloat("Saturation", &cb_luma_global_settings.GameSettings.HDRChrominance, 0.f, 2.f))
         {
            reshade::set_config_value(runtime, NAME, "HDRChrominance", cb_luma_global_settings.GameSettings.HDRChrominance);
         }
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         {
            ImGui::SetTooltip("Controls the global saturation/chrominance.");
         }
         DrawResetButton(cb_luma_global_settings.GameSettings.HDRChrominance, cb_default_game_settings.HDRChrominance, "HDRChrominance", runtime);

         if (ImGui::SliderFloat("Highlights Softening", &cb_luma_global_settings.GameSettings.HDRHighlightsSoftening, 0.f, 10.f))
         {
            reshade::set_config_value(runtime, NAME, "HDRHighlightsSoftening", cb_luma_global_settings.GameSettings.HDRHighlightsSoftening);
         }
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         {
            ImGui::SetTooltip("Softens the highlights without affecting the peak brightness.");
         }
         DrawResetButton(cb_luma_global_settings.GameSettings.HDRHighlightsSoftening, cb_default_game_settings.HDRHighlightsSoftening, "HDRHighlightsSoftening", runtime);

         if (ImGui::SliderFloat("Raised Blacks Reduction", &cb_luma_global_settings.GameSettings.RaisedBlacksReduction, 0.f, 1.f))
         {
            reshade::set_config_value(runtime, NAME, "RaisedBlacksReduction", cb_luma_global_settings.GameSettings.RaisedBlacksReduction);
         }
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         {
            ImGui::SetTooltip("Remaps raised or crushed blacks in more modern ways, without loosing the color tint.");
         }
         DrawResetButton(cb_luma_global_settings.GameSettings.RaisedBlacksReduction, cb_default_game_settings.RaisedBlacksReduction, "RaisedBlacksReduction", runtime);

         // Automatically re-build the LUT every frame the user settings are on screen, instead of checking if any parameters changed
         if (auto_rebuild_combined_lut || force_rebuild_combined_lut)
         {
            const std::unique_lock combined_luts_lock(game_device_data.combined_luts_mutex);
            for (auto& [resource, combined_lut] : game_device_data.combined_luts)
            {
               combined_lut.pending_rebuild = true;
            }
         }
      }

#if ENABLE_SR
      ImGui::NewLine();

      // TODO: render this below the SR selection
      // Disable the checkbox if SR is not enabled
      bool sr_enabled = device_data.sr_type != SR::Type::None;
      bool sr_forces_auto_exposure = device_data.sr_type == SR::Type::DLSS && (dlss_render_preset == 0 /*NVSDK_NGX_DLSS_Hint_Render_Preset_Default*/ || dlss_render_preset >= 12 /*NVSDK_NGX_DLSS_Hint_Render_Preset_L*/); // L and M are now default and ignore the fixed exposure

      if (!sr_enabled || sr_forces_auto_exposure)
         ImGui::BeginDisabled();
      if (ImGui::Checkbox("Super Resolution Auto Exposure", sr_forces_auto_exposure ? &sr_forces_auto_exposure : &sr_auto_exposure)) // Force show it as enabled if it's always on
      {
         reshade::set_config_value(runtime, NAME, "SuperResolutionAutoExposure", sr_auto_exposure);
      }
      if (!sr_enabled || sr_forces_auto_exposure)
         ImGui::EndDisabled();

      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
      {
         ImGui::SetTooltip("Enable Super Resolution (DLSS/FSR) to change this setting.");
      }

      // FSR 4 doesn't use the velocity factor
      if (device_data.sr_type == SR::Type::FSR)
      {
         ImGui::Checkbox("FSR Zero Velocity Factor", &fsr_zero_velocity_factor);
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         {
            ImGui::SetTooltip("Sets the FSR \"velocity factor\" to 0, which can improve the temporal stability of bright pixels.\nMight increase ghosting.");
         }
      }

      if (ImGui::TreeNode("Experimental Features"))
      {
         if (ImGui::Checkbox("Dithering Fix", &enable_dithering_fix))
         {
            reshade::set_config_value(runtime, NAME, "DitheringFix", enable_dithering_fix);
         }
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         {
            ImGui::SetTooltip("Fixes dithering issues that may appear when using DLSS/FSR with TAA. Very experimental. Requires restart.");
         }
         ImGui::TreePop();
      }
#endif

      UE::CameraHook::DrawSettings(runtime, NAME, engine_version.major == 3);
      UE::GameSpeedHook::DrawSettings(runtime, NAME);
      UE::ConsoleVariables::DrawSettings(runtime, NAME);
      UE::ConsoleVariables::Editor::DrawSettings();
   }

   void LoadConfigs() override
   {
      reshade::api::effect_runtime* runtime = nullptr;
      UE::CameraHook::LoadConfigs(runtime, NAME);
      UE::GameSpeedHook::LoadConfigs(runtime, NAME);
      UE::ConsoleVariables::LoadConfigs(runtime, NAME);
      reshade::get_config_value(runtime, NAME, "SuperResolutionAutoExposure", sr_auto_exposure);
      reshade::get_config_value(runtime, NAME, "DitheringFix", enable_dithering_fix);
      bool can_use_legacy_hdr = !post_process_engine_version.IsKnown() || post_process_engine_version.value >= 408;
      if (can_use_legacy_hdr)
      {
         reshade::get_config_value(runtime, NAME, "UseLegacyHDR", use_legacy_hdr);
         if (use_legacy_hdr)
         {
            cb_default_game_settings.HDRHighlightsHuePreservation = 0.667f;
            cb_default_game_settings.HDRHighlightsChrominancePreservation = 0.333f;
         }
      }
      reshade::get_config_value(runtime, NAME, "HDRHighlightsHuePreservation", cb_luma_global_settings.GameSettings.HDRHighlightsHuePreservation);
      reshade::get_config_value(runtime, NAME, "HDRHighlightsChrominancePreservation", cb_luma_global_settings.GameSettings.HDRHighlightsChrominancePreservation);
      reshade::get_config_value(runtime, NAME, "HDRChrominance", cb_luma_global_settings.GameSettings.HDRChrominance);
      reshade::get_config_value(runtime, NAME, "HDRHighlightsSoftening", cb_luma_global_settings.GameSettings.HDRHighlightsSoftening);
      reshade::get_config_value(runtime, NAME, "RaisedBlacksReduction", cb_luma_global_settings.GameSettings.RaisedBlacksReduction);
   }

   static void OnMapBufferRegion(reshade::api::device* device, reshade::api::resource resource, uint64_t offset, uint64_t size, reshade::api::map_access access, void** data)
   {
      SKIP_UNSUPPORTED_DEVICE_API(device->get_api());

      ID3D11Device* native_device = (ID3D11Device*)(device->get_native());
      ID3D11Buffer* buffer = reinterpret_cast<ID3D11Buffer*>(resource.handle);
      DeviceData& device_data = *device->get_private_data<DeviceData>();
      auto& game_device_data = GetGameDeviceData(device_data);

      if (game_device_data.found_per_view_globals)
      {
         return;
      }

      if (access == reshade::api::map_access::write_only || access == reshade::api::map_access::write_discard || access == reshade::api::map_access::read_write)
      {
         D3D11_BUFFER_DESC buffer_desc;
         buffer->GetDesc(&buffer_desc);

         if (buffer_desc.ByteWidth == global_cb_info.size)
         {
            device_data.cb_per_view_global_buffer = buffer;
            ASSERT_ONCE(!device_data.cb_per_view_global_buffer_map_data);
            device_data.cb_per_view_global_buffer_map_data = *data;
         }
      }
   }

   static void OnUnmapBufferRegion(reshade::api::device* device, reshade::api::resource resource)
   {
      SKIP_UNSUPPORTED_DEVICE_API(device->get_api());

      ID3D11Device* native_device = (ID3D11Device*)(device->get_native());
      ID3D11Buffer* buffer = reinterpret_cast<ID3D11Buffer*>(resource.handle);
      DeviceData& device_data = *device->get_private_data<DeviceData>();
      auto& game_device_data = GetGameDeviceData(device_data);

      // Already decided this frame
      if (game_device_data.found_per_view_globals)
      {
         device_data.cb_per_view_global_buffer_map_data = nullptr;
         device_data.cb_per_view_global_buffer = nullptr;
         return;
      }

      const bool is_global_cbuffer = device_data.cb_per_view_global_buffer != nullptr &&
                                     device_data.cb_per_view_global_buffer == buffer;
      ASSERT_ONCE(!device_data.cb_per_view_global_buffer_map_data || is_global_cbuffer);
      if (!is_global_cbuffer || device_data.cb_per_view_global_buffer_map_data == nullptr)
         return;

      float4* float_data = reinterpret_cast<float4*>(device_data.cb_per_view_global_buffer_map_data);
      const size_t size_float = static_cast<size_t>(global_cb_info.size) / sizeof(float4);

      const bool have_offsets =
         (global_cb_info.view_to_clip_start_index >= 0 && global_cb_info.view_size_and_inv_size_index >= 0);

      // If offsets are known, never rescan; just validate and return.
      if (have_offsets)
      {
         float4 vsize_and_inv_size = float_data[global_cb_info.view_size_and_inv_size_index];
         Matrix44F matrix_a;
         std::memcpy(&matrix_a, &float_data[global_cb_info.view_to_clip_start_index], sizeof(Matrix44F));
         bool is_global_cb = IsViewSizeInvSize(vsize_and_inv_size, device_data.render_resolution.x / device_data.render_resolution.y) && MatrixLikeProjection(matrix_a) && ProjectionHasJitter(matrix_a, {vsize_and_inv_size.z, vsize_and_inv_size.w});
         if (is_global_cb)
         {
            game_device_data.jitter.x = matrix_a.m20;
            game_device_data.jitter.y = matrix_a.m21;
            game_device_data.near_plane = ComputeNearPlane(matrix_a);
            game_device_data.far_plane = FLT_MAX;
            game_device_data.fov_y = ComputeFovY(matrix_a);
            device_data.render_resolution.x = vsize_and_inv_size.x;
            device_data.render_resolution.y = vsize_and_inv_size.y;
            game_device_data.found_per_view_globals = true;
         }
      }
      else
      {
         global_cb_info.view_size_and_inv_size_index = -1;
         global_cb_info.view_to_clip_start_index = -1;

         for (size_t i = 0; i + 1 < size_float; ++i)
         {
            const float4 vsize_and_inv_size = float_data[i];
            bool is_vsize_inv_size = IsViewSizeInvSize(vsize_and_inv_size, device_data.render_resolution.x / device_data.render_resolution.y);
            if (is_vsize_inv_size)
            {
               global_cb_info.view_size_and_inv_size_index = static_cast<int>(i);
               break;
            }
         }

         if (global_cb_info.view_size_and_inv_size_index < 0)
         {
            device_data.cb_per_view_global_buffer_map_data = nullptr;
            device_data.cb_per_view_global_buffer = nullptr;
            return;
         }

         // Now scan for adjacent matrix pairs that look like ViewToClip / ClipToView
         // Should be before the view size index so we can stop then, specially because previous matrices are sometimes towards the end.
         Matrix44F matrix_a;
         size_t stopping_index = static_cast<size_t>(global_cb_info.view_size_and_inv_size_index);
         float4 vsize_and_inv_size = float_data[global_cb_info.view_size_and_inv_size_index];
         for (size_t i = 0; i + 4 <= stopping_index; ++i)
         {
            std::memcpy(&matrix_a, &float_data[i], sizeof(Matrix44F));
            bool is_projection = MatrixLikeProjection(matrix_a) && ProjectionHasJitter(matrix_a, {vsize_and_inv_size.z, vsize_and_inv_size.w});
            if (is_projection)
            {
               game_device_data.jitter.x = matrix_a.m20;
               game_device_data.jitter.y = matrix_a.m21;
               game_device_data.near_plane = ComputeNearPlane(matrix_a);
               game_device_data.far_plane = FLT_MAX;
               game_device_data.fov_y = ComputeFovY(matrix_a);

               global_cb_info.view_to_clip_start_index = static_cast<int>(i);
               device_data.render_resolution.x = vsize_and_inv_size.x;
               device_data.render_resolution.y = vsize_and_inv_size.y;
               game_device_data.found_per_view_globals = true;
               break;
            }
         }
      }
      UpdateLODBias(device);
      device_data.cb_per_view_global_buffer_map_data = nullptr;
      device_data.cb_per_view_global_buffer = nullptr;
   }

   static void UpdateLODBias(reshade::api::device* device)
   {
      DeviceData& device_data = *device->get_private_data<DeviceData>();
#if DEVELOPMENT
      if (!custom_texture_mip_lod_bias_offset)
#endif
      {
         DeviceData& device_data = *device->get_private_data<DeviceData>();
         std::shared_lock shared_lock_samplers(s_mutex_samplers);

         const auto prev_texture_mip_lod_bias_offset = device_data.texture_mip_lod_bias_offset;
         if (device_data.sr_type != SR::Type::None && !device_data.sr_suppressed /*&& device_data.taa_detected*/)
         {
            device_data.texture_mip_lod_bias_offset = SR::GetMipLODBias(device_data.sr_type, device_data.render_resolution.y, device_data.output_resolution.y); // This results in -1 at output res (0 with XeSS)
         }
         else
         {
            // Reset to default (our mip offset is additive, so this is neutral)
            device_data.texture_mip_lod_bias_offset = 0.f;
         }
         const auto new_texture_mip_lod_bias_offset = device_data.texture_mip_lod_bias_offset;

         bool texture_mip_lod_bias_offset_changed = prev_texture_mip_lod_bias_offset != new_texture_mip_lod_bias_offset;
         // Re-create all samplers immediately here instead of doing it at the end of the frame.
         // This allows us to avoid possible (but very unlikely) hitches that could happen if we re-created a new sampler for a new resolution later on when samplers descriptors are set.
         // It also allows us to use the right samplers for this frame's resolution.
         if (texture_mip_lod_bias_offset_changed)
         {
            ID3D11Device* native_device = (ID3D11Device*)(device->get_native());
            // Collect the samplers to create first, as the map can't be iterated across lock changes (another thread could add a sampler in between, rehashing the map and invalidating the iterator)
            std::vector<std::pair<uint64_t, D3D11_SAMPLER_DESC>> samplers_to_create;
            for (const auto& samplers_handle : device_data.custom_sampler_by_original_sampler)
            {
               if (samplers_handle.second.contains(new_texture_mip_lod_bias_offset))
                  continue; // Skip "resolutions" that already got their custom samplers created
               D3D11_SAMPLER_DESC native_desc;
               reinterpret_cast<ID3D11SamplerState*>(samplers_handle.first)->GetDesc(&native_desc);
               samplers_to_create.emplace_back(samplers_handle.first, native_desc);
            }
            if (!samplers_to_create.empty())
            {
               shared_lock_samplers.unlock();
               std::unique_lock unique_lock_samplers(s_mutex_samplers);
               for (const auto& [sampler_handle, native_desc] : samplers_to_create)
               {
                  // The original sampler might have been destroyed, or its custom version created, while the lock was released
                  const auto custom_samplers_it = device_data.custom_sampler_by_original_sampler.find(sampler_handle);
                  if (custom_samplers_it != device_data.custom_sampler_by_original_sampler.end() && !custom_samplers_it->second.contains(new_texture_mip_lod_bias_offset))
                  {
                     custom_samplers_it->second[new_texture_mip_lod_bias_offset] = CreateCustomSampler(device_data, native_device, native_desc);
                  }
               }
            }
         }
      }
   }
};

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      Globals::SetGlobals(PROJECT_NAME, "Unreal Engine Generic Luma mod");
      Globals::VERSION = 1;

      // Defaults for new HDR (non "use_legacy_hdr"). We assume we'll be able to find the engine version etc.
      cb_default_game_settings.HDRHighlightsHuePreservation = 0.4f;
      cb_default_game_settings.HDRHighlightsChrominancePreservation = 0.2f;
      cb_default_game_settings.HDRChrominance = 1.0f;
      cb_default_game_settings.HDRHighlightsSoftening = 1.0f; // Neutral at 0, but we want some softening otherwise HDR is too aggressive by default as UE's curves are very contrasty
      cb_default_game_settings.RaisedBlacksReduction = 0.5f; // Vanilla would be 0 but 0.5 is generally nicer, especially for HDR
      cb_luma_global_settings.GameSettings = cb_default_game_settings;

      // Needed for Super Resolution mips bias
      enable_samplers_upgrade = true;

      // UE games scale the resolution by DPI, which is generally a bad thing for games
      UE::HighDPI::OnLoad();
      force_ignore_dpi = true;

      game = new UnrealEngine();
   }
   else if (ul_reason_for_call == DLL_PROCESS_DETACH)
   {
      reshade::unregister_event<reshade::addon_event::map_buffer_region>(UnrealEngine::OnMapBufferRegion);
      reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(UnrealEngine::OnUnmapBufferRegion);
      reshade::unregister_event<reshade::addon_event::destroy_resource>(UnrealEngine::OnDestroyResource);
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   // Needs to be done after core init (because it calls some ReShade funcs)
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      UE::HighDPI::RegisterEarlyLoad(hModule);

#if !DEVELOPMENT // Force HDR in dev mode, so we can easily debug textures
      reshade::get_config_value(nullptr, NAME, "FirstBoot", first_boot);
      if (first_boot)
      {
         reshade::set_config_value(nullptr, NAME, "FirstBoot", false);

         // Automatically enable HDR in the mod if it's supported on the primary display on first boot
         bool hdr_supported_display;
         bool hdr_enabled_display;
         Display::IsHDRSupportedAndEnabled(0, hdr_supported_display, hdr_enabled_display);
         enable_hdr = hdr_supported_display;

         reshade::set_config_value(nullptr, NAME, "EnableHDR", enable_hdr);
      }
      else
      {
         reshade::get_config_value(nullptr, NAME, "EnableHDR", enable_hdr);
      }
#endif
      next_boot_enable_hdr = enable_hdr;
      hdr_enabled = enable_hdr;
      // Meant for games that already have good HDR, or to simply keep the original SDR output
      if (!enable_hdr)
      {
         swapchain_format_upgrade_type = TextureFormatUpgradesType::None;
         swapchain_upgrade_type = SwapchainUpgradeType::None;
         texture_format_upgrades_type = TextureFormatUpgradesType::None;
         texture_format_upgrades_2d_size_filters = (uint32_t)TextureFormatUpgrades2DSizeFilters::None;
         force_disable_display_composition = true; // Avoid any changes to gamma, and hide HDR related settings from UI // TODO: there shouldn't be any anyway! Why is this needed? Couldn't we simply check "swapchain_format_upgrade_type", at least in some cases?
      }
      else
      {
         swapchain_format_upgrade_type = TextureFormatUpgradesType::AllowedEnabled;
         swapchain_upgrade_type = SwapchainUpgradeType::scRGB;
         texture_format_upgrades_type = TextureFormatUpgradesType::AllowedEnabled;
         enable_chain_indirect_texture_format_upgrades = ChainTextureFormatUpgradesType::DirectDependencies;

#if 0 // Not needed as it's done automatically now
         // TODO: these can mess up startup videos as they are written from the CPU (we might have fixed that now with live format data conversions). Also we need to upgrade 16:9 videos anyway?
         texture_upgrade_formats = {
            reshade::api::format::r8g8b8a8_unorm,
            reshade::api::format::r8g8b8a8_typeless,
            reshade::api::format::r8g8b8x8_unorm,
            reshade::api::format::b8g8r8a8_unorm,
            // Note: this format can mess up any bink videos, especially in older versions of UE, where they were written to in a UNORM shader, and then read as a UNORM_SRGB shader in the UI.
            reshade::api::format::b8g8r8a8_typeless,
            reshade::api::format::b8g8r8x8_unorm,
            reshade::api::format::b8g8r8x8_typeless,

            // sRGB formats are usually not used by UE post processing
            //reshade::api::format::r8g8b8a8_unorm_srgb,
            //reshade::api::format::r8g8b8x8_unorm_srgb,
            //reshade::api::format::b8g8r8a8_unorm_srgb,
            //reshade::api::format::b8g8r8x8_unorm_srgb,

            reshade::api::format::r10g10b10a2_typeless,
            reshade::api::format::r10g10b10a2_unorm,
         };
         texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution;
#else
         texture_format_upgrades_2d_size_filters = (uint32_t)TextureFormatUpgrades2DSizeFilters::None;
#endif

         constexpr bool extra_upgraded_formats = true;
         if (extra_upgraded_formats)
         {
            texture_upgrade_formats.emplace(reshade::api::format::r11g11b10_float); // Some games use this format for the whole post processing
            // Allow padding to 4 as UE always does it for screen space render targets
            texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio | (uint32_t)TextureFormatUpgrades2DSizeFilters::PadTo4Px | (uint32_t)TextureFormatUpgrades2DSizeFilters::No1Px;
            //enable_indirect_texture_format_upgrades = true; // Not needed until we have issues with negative values, which generally aren't a thing as UE natively supports FP16 formats.
         }

#if 0 // Not needed as we do it through "auto_texture_format_upgrade_shader_hashes", also we always create new resources for LUTs with Luma. We just use r.LUT.Size now
         if (inline_combined_lut_upgrade)
         {
            // LUT is usually 3D 32x (occasionally 2D, especially in older games)
            texture_format_upgrades_lut_size = default_combined_lut_size; // TODO: dimension can vary since 5.2, do this live! Or actually move it to upgrade LUTs with texture mirroring
            texture_format_upgrades_lut_dimensions = LUTDimensions::_2DAnd3D;
         }
#endif
      }
   }

   return TRUE;
}