#pragma once

// psrender — the public, instance-based rendering API for libpsrender.
//
// This is the front door callers use instead of the platform-specific static classes
// (render_context on PS4/Gnm, render_context_agc on PS5/Agc). It presents ONE shape for
// both platforms; the correct backend is selected at compile time (__ORBIS__ xor
// Prospero), since only one is ever linked into a build.
//
// Rewrite Phase 1: this is intentionally a thin adapter that forwards to the existing
// render_context / render_context_agc statics, so behavior is unchanged while call sites
// move onto the new API. Later phases replace those statics with real backend instances
// living behind this same interface, without callers having to change again.

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#include "imgui/imgui.h"

#ifdef __ORBIS__
#include "render_context.h"
#else
#include "render_context_agc.h"
#endif

namespace psrender
{
	// Draw observer (PS4 only). Called for every draw the game records (never ours), on the
	// thread recording it, just before the driver writes the draw packet at `cmd`.
	// `index_count` is 0 for draws whose count lives in GPU memory (indirect / opaque).
	//
	// Plugins that need per-draw information use this rather than hooking sceGnmDraw*
	// themselves: libpsrender already hooks them, and a function can only be hooked once.
	// Must be fast and must not record anything. Clear it, and let calls drain, before the
	// code it points at goes away.
	using draw_observer = void (*)(uint32_t* cmd, uint32_t index_count);
	inline std::atomic<draw_observer> on_game_draw{ nullptr };

	// The same draw, just after the driver wrote it: `cmd` to `cmd + num_dwords` is exactly what
	// the game reserved, on packet boundaries at both ends. `result` is the driver's; on failure
	// nothing was written. Same rules as on_game_draw.
	using draw_done_observer = void (*)(uint32_t* cmd, uint32_t num_dwords, int result);
	inline std::atomic<draw_done_observer> on_game_draw_done{ nullptr };

#ifdef __ORBIS__
	using texture          = ::texture;
	using platform_context = ::render_context;
#else
	using texture          = ::texture_agc;
	using platform_context = ::render_context_agc;
#endif

	// Feature bits passed in config::features. For now these alias the existing
	// render_flags* enum values so init() is a pure pass-through to
	// platform_context::create(); a later phase folds the three platform flag enums
	// (render_flags_base / render_flags / render_flags_agc) into this single set.
	// There is no submission / ordering choice to make: the overlay is always drawn after the
	// game's frame and before that frame's flip on the GPU (vsync on or off), see render_context.h.
	enum feature : uint32_t
	{
		imgui              = FunctionImGui,
		debug_overlay      = FunctionRenderDebug,
		unlock_fps         = UnlockFps,
		// PM4 render-target discovery is on by default now (see render_context.h); this bit
		// is kept for callers that want to be explicit, but passing it is a no-op.
		pm4_discovery      = UsePm4RenderTarget,
#ifdef __ORBIS__
		// Gnm-only concepts (see render_context.h). No-ops / undefined on Agc, which is
		// why they are not exposed there.
		vsync              = FlipModeVSync,
		// Opt out of PM4 discovery back to the fragile SceVideoOutBuffers struct offsets.
		legacy_videoout    = LegacyVideoOut,
#endif
	};

	struct config
	{
		uint32_t                      features = 0;
		std::function<void(int)>      on_frame;       // invoked once per flip with the display buffer index
		std::function<void(ImGuiIO&)> on_load_fonts;  // optional; called during ImGui font setup
	};

	// The single overlay renderer for the process. Access via renderer::get().
	class renderer
	{
	public:
		static renderer& get();

		bool init(const config& cfg);
		void shutdown();

		// Drive these from inside config::on_frame.
		bool begin_frame(int flip_index);
		void update_frame();
		void end_frame();

#ifndef __ORBIS__
		// Hand the overlay the game's scan-out buffers directly — same arguments the game gave
		// sceVideoOutRegisterBuffers2. For late injection, when that call already happened before
		// the module loaded (the hook never saw it) and the game's own command stream doesn't
		// reveal the target either. Typically called from on_frame, once the game's table is set.
		void set_scanout_buffers(int32_t bufferIndexStart, const SceVideoOutBuffers* buffers, int32_t bufferNum, const SceVideoOutBufferAttribute2* attribute);
#endif

		bool is_running() const;
		bool display_size(uint32_t& out_width, uint32_t& out_height) const;

		// The renderer's direct-memory pools, for callers recording their own GPU work (custom
		// shaders, vertex/index/constant buffers, textures, render targets). Null until init()
		// succeeds and after shutdown(); anything allocated from them must be freed before
		// shutdown(), which releases the pools.
		//   garlic: GPU-local (PS4 Garlic / PS5 MTYPE_C). Textures, render targets, shaders and
		//           other memory the CPU writes once or not at all.
		//   onion:  CPU-write / GPU-read (PS4 Onion / PS5 MTYPE_C_SHARED). Per-frame dynamic data
		//           such as vertex/index/constant buffers the CPU fills every frame.
		psutil::memory::direct_memory_allocator* garlic_allocator() const;
		psutil::memory::direct_memory_allocator* onion_allocator() const;

		// Create a texture from a file path or URL. On Gnm the renderer also tracks it for
		// cleanup; on Agc it is constructed directly (no registry yet).
		texture create_texture(const std::string& path, bool use_cache = false);

		// The platform backend, for platform-specific diagnostics (e.g. the Gnm backend's
		// compositor counters). Null before init() / after shutdown().
		platform_context* backend();

	private:
		renderer() = default;
		renderer(const renderer&)            = delete;
		renderer& operator=(const renderer&) = delete;
	};
}
