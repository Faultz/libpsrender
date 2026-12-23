#pragma once

// render_context_base — the abstract backend interface shared by render_context (Gnm/ORBIS)
// and render_context_agc (Agc/Prospero).
//
// Rewrite note: this used to be an all-static "utility class" base (every member static,
// called as render_context::foo()). It is now a real abstract base with a virtual lifecycle
// and per-instance state. The concrete backend is created and owned by psrender::renderer
// as a std::unique_ptr and selected at compile time (ORBIS xor Prospero — only one is ever
// linked). Callers go through psrender::renderer, never through these classes directly.
//
// Because the flip/submit hooks are installed with minhook and must be plain function
// pointers, the hook thunks stay static functions and reach the live backend through the
// single active() pointer below (set by the concrete backend's create(), cleared by its
// release()). The ImGui platform backends use the same pointer to read allocators / display
// size. That one pointer is the only static bridge; all real state lives on the instance.
//
// What lives here is only what is genuinely identical between the two backends — allocator
// ownership, the ImGui lifecycle flags, frame/debug bookkeeping, plus the pure-virtual
// lifecycle both implement. Device and command-buffer objects, render target capture,
// submission and hook installation stay in the derived classes, because Gnm and Agc differ
// enough there (flip-integrated submit vs decoupled submit+flip, PM4 scanning vs
// sceVideoOutRegisterBuffers2, ...) that a common shape would be artificial — see the file
// comment at the top of render_context_agc.h for the specifics.

#include <libpsutil.h>

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "imgui/imgui.h"

// Bits common to both backends. Values match what render_context.h originally defined
// (unchanged, to avoid touching the tested ORBIS flag combinations odyssey-game/prx.cpp
// already passes) — the gaps are where each backend's own platform-specific bits
// (SubmitSelf, FlipModeVSync, InjectDCB, UsePm4RenderTarget on the Gnm side) live,
// declared in that backend's own header instead of here.
enum render_flags_base : uint32_t
{
	RenderBeforeFlip    = 1 << 0,	// ignored: the overlay is always drawn before the flip it belongs to
	// 1 << 1 reserved — render_context::SubmitSelf (ORBIS-only)
	FunctionImGui       = 1 << 2,
	FunctionRenderDebug = 1 << 3,
	// 1 << 4, 1 << 5, 1 << 6 reserved — formerly flip-hook selectors, see
	// render_context.h's render_flags for why they're unused now.
	StateRunning        = 1 << 7,
	StateDestroying     = 1 << 8,
	// 1 << 9 reserved — render_context::FlipModeVSync (ORBIS-only)
	UnlockFps           = 1 << 10,
	// 1 << 11, 1 << 12 reserved — render_context::InjectDCB / UsePm4RenderTarget (ORBIS-only)
};

enum render_label_base : uint64_t
{
	label_active = 0x0,
	label_free = 0x1,
};

struct debug_context_base
{
	uint64_t last_frame_time = 0;
	std::vector<float> frame_fps_history;
};

class render_context_base
{
public:
	virtual ~render_context_base() = default;

	// Lifecycle — implemented by each backend. Driven by psrender::renderer.
	virtual bool create(uint32_t flags, std::function<void(int)> user_callback = nullptr, std::function<void(ImGuiIO&)> load_fonts_cb = nullptr) = 0;
	virtual void release() = 0;

	virtual bool begin_frame(int flip_index) = 0;
	virtual void update_frame() = 0;
	virtual void end_frame() = 0;

	virtual bool get_display_size(uint32_t& out_width, uint32_t& out_height) = 0;

	// Shared accessors (per-instance).
	int get_target_count() const { return target_count; }
	bool is_initialized() const { return (flags & StateRunning) != 0; }

	uint32_t get_flags() const { return flags; }
	void set_flags(uint32_t new_flags) { flags = new_flags; }
	void add_flags(uint32_t new_flags) { flags |= new_flags; }

	void set_user_callback(std::function<void(int)> callback) { user_callback = callback; }

	psutil::memory::direct_memory_allocator* get_garlic_allocator() const { return garlic_memory_allocator; }
	psutil::memory::direct_memory_allocator* get_onion_allocator() const { return onion_memory_allocator; }

	debug_context_base& get_debug_context() { return debug_ctx; }

	// The live backend, for the minhook detour thunks and the ImGui platform backends
	// (both of which run outside any instance context). Null before create() / after
	// release().
	static render_context_base* active() { return s_active; }

	// Every minhook thunk opens one of these first thing. release() disables the hooks and then
	// waits for the count to reach zero before freeing anything: a thread that entered a thunk just
	// before the hooks went away is still using the backend, and still has to call the original
	// through a trampoline that must not be freed under it. It is static because it has to outlive
	// the instance the thunks reach through active().
	struct hook_guard
	{
		hook_guard()  { s_hooks_in_flight.fetch_add(1); }
		~hook_guard() { s_hooks_in_flight.fetch_sub(1); }

		hook_guard(const hook_guard&)            = delete;
		hook_guard& operator=(const hook_guard&) = delete;
	};

	// Waits until no thread is inside a hook thunk; false on timeout.
	static bool wait_for_hooks(uint32_t timeout_us);

protected:
	// Allocates the garlic (GPU-local) and onion (CPU-write/GPU-read) direct-memory pools
	// every backend needs, including the direct-memory-plugin.sprx reattach fallback for
	// when a pool is already owned (e.g. recreating the render context without a full
	// process restart). Handles the ORBIS Garlic/Onion vs Prospero MTYPE_C/MTYPE_C_SHARED
	// split (Prospero's unified memory architecture dropped the separate GPU
	// write-combine/CPU write-back buses PS4 had) in one place.
	bool create_allocators(size_t garlic_size, size_t onion_size);
	void release_allocators();

	uint32_t flags = 0;
	int target_count = 0;
	std::function<void(int)> user_callback;
	debug_context_base debug_ctx;
	psutil::memory::direct_memory_allocator* garlic_memory_allocator = nullptr;
	psutil::memory::direct_memory_allocator* onion_memory_allocator = nullptr;

	// Set to `this` by the concrete backend's create(); reset to nullptr by its release().
	inline static render_context_base* s_active = nullptr;

public:
	// Test switch (ORBIS): build the renderer's pools from GPU-visible flexible memory even when
	// direct memory is available, as a process with none left would. Set before init().
	inline static bool force_flexible_pools = false;

	inline static std::atomic<int> s_hooks_in_flight{ 0 };
};
