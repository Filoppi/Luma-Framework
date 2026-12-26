#pragma once

#include <algorithm>
#include <cmath>
#include <cfloat>
#include <map>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Resource;
struct IDXGIAdapter;

namespace SR
{
	// Note that these don't necessarily match 1:1 with classes, some might be different configurations of the same implementation.
	enum class UserType
	{
		None,
		Auto,
		DLSS,
		FSR_3,
		FSR_4,
		XeSS,
	};

	// Don't reorder these, shaders read them through "LumaSettings.SRType". The automatic selection order is in "GetAutoType()".
	enum class Type
	{
		DLSS,
		FSR,
		FSR_4,
		XeSS,
		None = -1
	};

	__forceinline bool AreTypesEqual(UserType user_type, Type type)
	{
		switch (user_type)
		{	
		case SR::UserType::None:
			return type == Type::None;
		case SR::UserType::Auto:
			return false; // Picked once all of them are initialized (see "GetAutoType()")
		case SR::UserType::DLSS:
			return type == Type::DLSS;
		case SR::UserType::FSR_3:
			return type == Type::FSR;
		case SR::UserType::FSR_4:
			return type == Type::FSR_4;
		case SR::UserType::XeSS:
			return type == Type::XeSS;
		}
		return false;
	}

	constexpr const char* GetTypeName(Type type)
	{
		switch (type)
		{
		case Type::DLSS:
			return "DLSS";
		case Type::FSR:
			return "FSR 3";
		case Type::FSR_4:
			return "FSR 4";
		case Type::XeSS:
			return "XeSS";
		case Type::None:
			break;
		}
		return "None";
	}
	
	// E.g. use base 2 for x and base 3 for y.
	// Index should go from 0 to phases-1.
	// Returns [-0.5 0.5] (pixel space).
	constexpr float HaltonSequence(unsigned int index, unsigned int base)
	{
      index += 1; // Add 1 to avoid skewing towards 0, given that 0 always results in 0.
		float result = 0.0f;
		float inv_base = 1.0f / float(base);
		float fraction = inv_base;
		while (index > 0)
		{
			result += float(index % base) * fraction;
			index /= base;
			fraction *= inv_base;
		}
		return result - 0.5;
	}

	// 8 is usually great for native resolution TAA
	constexpr int GetDefaultJitterPhases() { return 8; }
	
	static float GetMipLODBias(float render_height, float output_height)
	{
		return std::log2(float(render_height) / float((std::max)(render_height, output_height))) - 1.f;
	}
	static float GetMipLODBias(unsigned int render_height, unsigned int output_height)
	{
		return GetMipLODBias(float(render_height), float(output_height));
	}
	// The XeSS guide asks for log2(render / output), without DLSS and FSR's extra -1 (so 0 at native resolution)
	static float GetMipLODBias(Type type, float render_height, float output_height)
	{
		const float bias = GetMipLODBias(render_height, output_height);
		return (type == Type::XeSS ? (bias + 1.f) : bias);
	}

	struct SettingsData
	{
		unsigned int output_width = 1;
		unsigned int output_height = 1;

		// In case of dynamic resolution, it's the target res (the mid point one).
		unsigned int render_width = 1;
		unsigned int render_height = 1;
		// TODO: add min/max render res for dynamic res
		// Whether dynamic rendering resolution is requested/desired
		bool dynamic_resolution = false;

		// Whether buffers are in linear space HDR or gamma space sRGB (depending on the implementation they might be required to be UNORM, ro also be fine as FLOAT)
		bool hdr = true;
		bool inverted_depth = false;
		bool mvs_jittered = false;
		// MVs need to have positive values when moving towards the top left of the screen
		float mvs_x_scale = 1.f; // Flip or scale by render res
		float mvs_y_scale = 1.f; // Flip or scale by render res
		// Alternatively, either force the exposure to 1 (or 0.18 mid grey) if we run after tonemapping, or feed the correct one if we run before
		bool auto_exposure = false;
		// Render preset hint if supported.
		unsigned int render_preset = 0;
		bool use_firefly_swatter = false;

		bool operator==(const SettingsData& other) const {
			return 
				(output_width == other.output_width) &&
				(output_height == other.output_height) &&
				(render_width == other.render_width) &&
				(render_height == other.render_height) &&
				(dynamic_resolution == other.dynamic_resolution) &&
				(hdr == other.hdr) &&
				(inverted_depth == other.inverted_depth) &&
				(mvs_jittered == other.mvs_jittered) &&
				(fabs(mvs_x_scale - other.mvs_x_scale) < FLT_EPSILON) &&
				(fabs(mvs_y_scale - other.mvs_y_scale) < FLT_EPSILON) &&
				(auto_exposure == other.auto_exposure) &&
				(render_preset == other.render_preset) &&
				(use_firefly_swatter == other.use_firefly_swatter);
    	}
	};

	// Interface to be subclassed. Represents a handle.
	struct InstanceData
	{
		bool							is_supported = false;
		// Whether "Auto" can pick it. FSR 4 and XeSS turn this off on other vendors' GPUs, where they run a fallback model.
		bool							auto_selectable = true;

		bool							supports_dynamic_resolution = true;
		// Whether it supports an input resolution lower than an output one. As opposite to matching resolutions (AA only). None of them support downscaling as of now.
		bool							supports_upscaling = true;
		// Whether the aspect ratio is expected to be the same between the render resolution and the output resolution
		bool							supports_non_uniform_aspect_ratio_upscaling = true;
		// Whether the application can just pick any rendering resolution (without any restrictive boundaries), or whether it needs to query the supported ones from the SR implementation
		bool							supports_arbitrary_resolutions = true;
		// Whether the jittering phase/period is determined by the implementation or can be picked by the application
		bool							supports_arbitrary_jitter_phases = true;
		bool							supports_sdr = true;
		// Whether the implementation will preserve negative values in scRGB linear buffers, instead of clipping them (all sr implementations support hdr float buffers).
		// Most implementations will assume sRGB/Rec.709 colors.
		bool							supports_scrgb_hdr = false;
		bool							requires_unordered_access_output_texture = true;
		bool							automatically_restores_pipeline_state = false;
		unsigned int				min_resolution = 1; // Min width or height

		SettingsData				settings_data = {};

		virtual ~InstanceData() {}
	};

	// The first supported type in order of preference. FSR 4 and XeSS go before FSR 3 given they are only auto selectable on their vendor's GPUs.
	inline Type GetAutoType(const std::map<Type, InstanceData*>& instances)
	{
		for (const Type type : {Type::DLSS, Type::FSR_4, Type::XeSS, Type::FSR})
		{
			const auto it = instances.find(type);
			if (it == instances.end())
				continue;
			const InstanceData* instance = it->second;
			if (instance && instance->is_supported && instance->auto_selectable)
				return type;
		}
		return Type::None;
	}

#if DEVELOPMENT
	// Asks the SR implementations that support it to draw their debug view in the output
	inline bool debug_view = false;
#endif

	// A super resolution implementation,
	// this is a generic term to include Temporal Anti Aliasing (with jittered rendering and motion vectors) and upscaling.
	class SuperResolutionImpl
	{
	public:
		// The implementations are owned and deleted through this base.
		// A new virtual must also be forwarded by the DEVELOPMENT MCP wrapper ("SrTap" in "mcp_server.inl"), or it silently gets the defaults below there.
		virtual ~SuperResolutionImpl() = default;
		virtual bool HasInit(const InstanceData* data) const { return false; }
		// Needs init to be called first
		virtual bool IsSupported(const InstanceData* data) const { return false; }

		// Must be called once before usage. Still expects Deinit() to be called even if it failed.
		// Returns whether this SR implementation is supported by hardware and driver.
		// Fill in a data "handle", there can be more than one at a time.
		virtual bool Init(InstanceData*& data, ID3D11Device* device, IDXGIAdapter* adapter = nullptr) { return false; }
		// Should be called before shutdown or on device destruction.
		virtual void Deinit(InstanceData*& data, ID3D11Device* optional_device = nullptr) {}
		// Called when it stops being the selected one. It stays initialized, but can release what it costs while unused.
		virtual void ReleaseResources(InstanceData* data) {}

		// Note that this might expect the same command list all the times.
		// Returns true if the settings changed or were up to date.
		virtual bool UpdateSettings(InstanceData* data, ID3D11DeviceContext* command_list, const SettingsData& settings_data) { return false; }

		struct DrawData
		{
			bool reset = false;

			ID3D11Resource* output_color = nullptr;
			ID3D11Resource* source_color = nullptr;
			ID3D11Resource* motion_vectors = nullptr;
			ID3D11Resource* depth_buffer = nullptr; // SR expects the depth to be the device/HW one (1 being near, not 1 being the camera (linear depth)), though it might actually not matter

			// Optional data:
			ID3D11Resource* exposure = nullptr; // Can be left nullptr to default to 1 or to auto exposure
			ID3D11Resource* bias_mask = nullptr; // Reactivity/Bias mask (might not be used by all SR implementations)
			ID3D11Resource* transparency_alpha = nullptr; // Amount of intensity in this pixel (only used by some FSR implementations)

			unsigned int render_width = 0;
			unsigned int render_height = 0;

			float pre_exposure = 0.f; // Ignored if 0
			float jitter_x = 0.f; // In pixel space (from -0.5 to 0.5, the value here is influenced by resolution)
			float jitter_y = 0.f; // In pixel space (from -0.5 to 0.5, the value here is influenced by resolution)
			float vert_fov = 0.f; // Radians. Ignored if 0 (not always needed)
			float near_plane = 0.01f; // In meters
			float far_plane = 1000.f; // In meters
			float time_delta = -1.f; // Seconds. Ignored if < 0 (not always needed)
			unsigned long long frame_index = 0;
			float user_sharpness = -1.f; // Ignored/default if < 0. Neutral at 0 (at least in FSR).
			float fsr_velocity_factor = 1.f; // FSR 3 only. 0 can improve the temporal stability of bright pixels, 1 is the default. Clamped to [0, 1].
		};

		// Returns true if drawing didn't fail.
		// Note that this might expect the same command list all the times.
		virtual bool Draw(const InstanceData* data, ID3D11DeviceContext* command_list, const DrawData& draw_data) { return false; }

		// Returns the suggested or requested period, depending on the implementation.
		// All implementations work well with Halton for now, so always use that.
		virtual int GetJitterPhases(const SR::InstanceData* data) const { return 1 /*jitters disabled*/; }

		// False while "Draw()" succeeds without upscaling yet (the SR bridge's helper is still starting)
		virtual bool IsReady(const InstanceData* data) const { return true; }

		// Returns the suggested mip lod bias for the current resolution scale.
		// This assumes the jitter phases are increased with lower resolution scales.
		// -1 at native resolution as we'd still be running TAA.
		static float GetMipLODBias(const SR::InstanceData* data)
		{
			return SR::GetMipLODBias(data->settings_data.render_height, data->settings_data.output_height);
		}
		
		// Whether the implementation leaves the state dirty compared to when it begun
		virtual bool NeedsStateRestoration() const { return false; }
	};
}
