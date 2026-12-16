#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <kernel.h>

#include <gnm.h>
#include <gnmx.h>
#include <shader_liveediting.h>

#include <libpsutil.h>

#include "render_context_base.h"
#include "pm4/pm4_render_target.h"

#include <mutex>

#include "imgui/backend/imgui_impl_orbis.h"
#include "imgui/backend/imgui_impl_gnm.h"

#include "utils/texture.h"

struct SceVideoOutBuffer
{
	void* videoBuffer;
	size_t idk;
	char _0x00[0x10];
};


// bits - 0x298
// width - 0x214
struct SceVideoOutBuffers
{
	char _0x00[0x48];
	SceVideoOutBuffer buffers[5];	// 0x48
	char _0xA0[0x1B0];				// 0xE8
	unsigned int formatBits;		// 0x298
	char unk[8];
	int width;
	int height;
};

// Which of the three flip entry points is driving the overlay. All three are hooked
// because there's no way to know up front which one a game uses, but some games call
// more than one of them (e.g. a submit path on the RHI thread plus sceVideoOutSubmitFlip
// on the present thread). Letting more than one drive the user callback re-enters ImGui's
// single global frame state and trips "Forgot to call Render() or EndFrame() at the end
// of the previous frame?", so the first path to fire claims the overlay and the other two
// forward straight to the original for the rest of the process.
enum class flip_path
{
	none = 0,
	gnm,
	gnm_workload,
	video_out,
};

// label_active/label_free, and the RenderBeforeFlip/FunctionImGui/FunctionRenderDebug/
// StateRunning/StateDestroying/UnlockFps bits, now live in render_context_base.h's
// render_label_base/render_flags_base — identical on both backends, so no reason to
// define them twice. Only the ORBIS-specific bits stay here, filling the gaps left
// between the shared ones (see the comment in render_flags_base for which bit is which).
enum render_flags
{
	// Ignored (kept so existing callers still compile). How the overlay is submitted is no longer a
	// choice: it is always ordered after the game's rendering and before the flip on the GPU, see
	// splice_overlay() and the sceVideoOutSubmitFlip hook. Same for InjectDCB and RenderBeforeFlip.
	SubmitSelf = 1 << 1,

	// 1 << 4, 1 << 5, 1 << 6 formerly selected which of sceGnmSubmitAndFlipCommandBuffers
	// / ...ForWorkload / sceVideoOutSubmitFlip to hook (HookFlip / HookFlipForWorkload /
	// HookFlipVideoOut). create() now always hooks all three and works out which one
	// actually drives the overlay at runtime instead — see flip_path / claim_flip_path.

	FlipModeVSync = 1 << 9,

	InjectDCB = 1 << 11, // Ignored: the overlay DCB is always spliced into the game's flip submit now

	// Source render target buffer/width/height/format from the game's own PM4 stream
	// (see pm4::find_largest_render_target) instead of the private SceVideoOutBuffers
	// struct. Targets are populated live by the sceGnmSubmitAndFlip* hooks as the game
	// submits, rather than being derived up front in create_render_targets().
	//
	// As of the rewrite this is the DEFAULT: create() turns it on unless LegacyVideoOut is
	// requested, so callers get the robust path without asking. It stays a named bit because
	// all the internal `flags & UsePm4RenderTarget` checks key off it.
	UsePm4RenderTarget = 1 << 12,

	// Opt back into the old, fragile discovery path: read the private SceVideoOutBuffers
	// struct at reverse-engineered offsets (formatBits@0x298, width/height) instead of the
	// PM4 stream. Only for the rare case PM4 discovery misbehaves on a specific title; the
	// offsets have needed re-reversing before, which is exactly why PM4 is now the default.
	LegacyVideoOut = 1 << 13
};

// One per display buffer slot. Each slot records into its own context (command + resource buffer),
// so a slot is only reused once the GPU has finished its previous overlay (context_label), without
// stalling the CPU on every frame.
struct frame_context
{
	sce::Gnmx::LightweightGfxContext* context;
	sce::Gnm::RenderTarget* target;
	volatile uint64_t* context_label;	// label_free once the GPU finished this slot's last overlay
};

// How end_frame() hands the recorded overlay to the GPU; set by the flip hook that drives the frame.
enum class overlay_submit
{
	// sceGnmSubmitAndFlip*: the hook splices our DCB into the game's own submit, in front of the
	// game's flip packet, so the flip cannot happen before the overlay is drawn (vsync on or off).
	splice,
	// sceVideoOutSubmitFlip: no DCB to splice into; end_frame() submits, and the hook waits for
	// completion before forwarding the flip.
	own_submit,
};

class eqevent
{
public:
	eqevent() = default;
	~eqevent();
	void create(const std::string& name);
	void release();

	bool wait();

	SceKernelEqueue equeue;
	std::string name;
};

// Same shape as render_context_base's debug_context_base — kept as an alias (rather
// than switching every debug_ctx.field / get_debug_context() caller in
// render_context.cpp over to the base's type name) purely to minimize the diff here.
using debug_context = debug_context_base;

// GNM (PS4) overlay backend. One instance, owned by psrender::renderer. See
// render_context_base.h for why the class is instance-based now and how the static hook
// thunks reach it (active()).
class render_context : public render_context_base
{
public:
	render_context() = default;

	bool create(uint32_t flags, std::function<void(int)> user_callback = nullptr, std::function<void(ImGuiIO&)> load_fonts_cb = nullptr) override;
	void release() override;

	bool begin_frame(int flip_index) override;
	void update_frame() override;
	void end_frame() override;

	void stall();
	void advance_frame();

	texture create_texture(const std::string& file, bool should_use_cache = false);

	bool is_target_srgb();

	uint32_t get_video_handle() { return video_out_handle; }
	uint64_t get_video_module_base() { return video_out_module_base; }
	SceVideoOutBuffers* get_video_out_info() { return video_out_info; }

	// Current display size, regardless of source: video_out_info normally, or the
	// PM4-captured render target under UsePm4RenderTarget (video_out_info is never
	// populated in that mode, so get_video_out_info() alone isn't safe to use for this).
	// Returns false if nothing is known yet (e.g. UsePm4RenderTarget before the game's
	// first submit) — callers should skip using width/height for that frame.
	bool get_display_size(uint32_t& out_width, uint32_t& out_height) override;

	std::vector<texture>& get_textures() { return textures; }
	std::vector<sce::Gnm::RenderTarget>& get_render_targets() { return render_targets; }
	sce::Gnmx::LightweightGfxContext* get_current_context() { return current_lw_context; }

	frame_context* get_current_frame_context() { return curr_frame_context; }
	frame_context* get_previous_frame_context() { return prev_frame_context; }
	uint32_t get_current_frame_index() { return curr_frame_index; }
	uint32_t get_previous_frame_index() { return prev_frame_index; }

	void dump_render_targets();
	void dump_textures();

	// Largest render target seen in the most recent submit, reconstructed from the
	// game's own PM4 command stream (see pm4::find_largest_render_target). Distinct
	// from get_render_targets(), which are the overlay's own targets tied to the
	// swapchain buffer.
	bool get_captured_render_target(sce::Gnm::RenderTarget& out) { if (!has_captured_render_target) return false; out = captured_render_target; return true; }

	// dump_dcb toggle is read/written from the debug overlay and the flip thunks.
	bool dump_dcb = false;

private:
	bool create_device();
	bool create_render_targets();
	bool create_event_queue();
	bool create_contexts();

	void clear_submits();

	// True only for the flip path that owns the overlay: the first path to call this
	// claims it, and every other path gets false from then on. See flip_path above.
	bool claim_flip_path(flip_path path);

	// True once every display buffer slot has a render target, i.e. there's nothing
	// left for the submit observers to look for.
	bool all_render_target_slots_captured();

	// Scans a plain (non-flip) submit and stashes what it finds as the pending capture.
	void observe_submit(void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, uint32_t count);

	// Works out this flip's render target and binds it to the given display buffer slot.
	void capture_flip_render_target(void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, uint32_t count, uint32_t displayBufferIndex);

	// Cross-checks a slot's PM4-captured target against the buffer video out registered for that
	// display index, once per slot. A slot captured with another slot's buffer is corrected; one
	// that matches no registered buffer is reported (the overlay would be drawn somewhere that is
	// never shown, which looks like flicker).
	void verify_slot_target(uint32_t video_handle, uint32_t slot);
	void* registered_display_buffer(uint32_t video_handle, uint32_t slot);

	void install_wireframe_hooks(const char* gnm_driver_library);

	// Moves the game's 64-dword flip packet (the last command of its last DCB, written by
	// prepareFlip*()) to the end of our recorded overlay DCB and builds the submit arrays: the game's
	// work, then our overlay, then the game's own flip packet. The packet is copied verbatim, so any
	// label / EOP the game attached to its flip still fires. Returns false (submit unchanged, no
	// overlay this frame) if the game's last DCB does not end with a flip packet.
	static constexpr uint32_t kMaxSubmitDcbs = 16;
	bool splice_overlay(uint32_t count, void* dcbs[], uint32_t* sizes, void* ccbs[], uint32_t* ccb_sizes,
		void* out_dcbs[], uint32_t out_sizes[], void* out_ccbs[], uint32_t out_ccb_sizes[], uint32_t& out_count);

	// The driver refused a submit splice_overlay() built: release the slot it marked busy (nothing of
	// ours reached the GPU) and report it. The caller then submits the game's original buffers.
	void on_splice_rejected(int result);

public:
	// ── Depth buffer discovery, on demand ────────────────────────────────────
	// Scans every submit of the next `frames` frames for the depth buffers the game's
	// draws use. Not done all the time: it walks the whole PM4 stream of each submit.
	void request_depth_scan(uint32_t frames);

	// The depth buffers the last finished scan found, most draws first. Returns how many.
	uint32_t get_depth_targets(pm4::depth_target* out, uint32_t max);

	// Bumped each time a scan finishes, so a caller can tell a new result from the last.
	uint32_t depth_scan_serial() const { return depth_serial.load(); }

	// True while a scan is still collecting.
	bool depth_scan_running() const { return depth_scan_frames.load() != 0; }

private:
	void observe_depth(void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, uint32_t count);
	void depth_frame_done();

	std::mutex            depth_lock;
	pm4::depth_list       depth_accum;
	pm4::depth_list       depth_result;
	std::atomic<uint32_t> depth_scan_frames{ 0 };
	std::atomic<uint32_t> depth_serial{ 0 };

	// Waits (bounded) until the GPU wrote label_free; false on timeout.
	static bool wait_label(volatile uint64_t* label, uint32_t timeout_us);

	// Restores the hooked functions' prologues but keeps the trampolines, so calls already inside
	// a thunk can still reach the originals. release_hooks() frees them afterwards.
	void disable_hooks();
	void release_hooks();
	void release_device();
	void release_render_targets();
	void release_event_queue();
	void release_contexts();

	void dump();

	void lazy_init_non_pm4(uint32_t handle);

	// The live GNM backend, for the static minhook thunks below. Set in create(), cleared
	// in release(). (render_context_base::active() holds the same pointer as the base type.)
	static render_context* instance() { return static_cast<render_context*>(active()); }

	// per frame context
	uint32_t prev_frame_index = 0;
	uint32_t curr_frame_index = 0;

	frame_context* prev_frame_context = nullptr;
	frame_context* curr_frame_context = nullptr;

	sce::Gnmx::LightweightGfxContext* current_lw_context = nullptr;

	SceVideoOutBuffers* video_out_info = nullptr;

	std::vector<sce::Gnm::RenderTarget> render_targets;
	bool target_is_srgb = false;

	// per instance context
	static constexpr uint32_t kMaxFrameContexts = 3; // hard cap on distinct displayBufferIndex slots we support
	sce::Gnmx::LightweightGfxContext* context = nullptr;
	frame_context* frame_contexts[kMaxFrameContexts] = {};
	eqevent eop_event_queue;

	// release objects (used when releasing)
	volatile uint64_t* release_label = nullptr;
	static constexpr uint64_t release_value = 1; // (label_free)

	uint32_t video_out_handle = 0;
	uint64_t video_out_module_base = 0;

	std::vector<texture> textures;

	bool dcb_frame_ready = false;
	bool frame_begun = false;	// begin_frame() succeeded and end_frame() has not consumed it yet
	overlay_submit submit_mode = overlay_submit::splice;

	sce::Gnm::RenderTarget captured_render_target;
	bool has_captured_render_target = false;

	// Most recent target seen by the plain submit hooks. Many games do all of their
	// rendering through sceGnmSubmitCommandBuffers and hand the flip call a small
	// flip-only command buffer with no draws in it at all, so the target has to be
	// picked up from the submits that precede the flip and applied when it arrives.
	sce::Gnm::RenderTarget pending_render_target;
	bool has_pending_render_target = false;

	// Non-PM4, late-load: sceVideoOutOpen returned RESOURCE_BUSY at create() time
	// because the game already opened the port. video_out_info is populated on the
	// first flip call via lazy_init_non_pm4() instead.
	bool video_out_lazy_init = false;
	void* (*video_out_get_fn)(int, int) = nullptr;

	// One entry per displayBufferIndex slot: once a render target has been captured for
	// a slot, its buffer/format/size don't change frame to frame, so the submit hooks
	// stop re-scanning that slot's DCBs on every call.
	bool render_target_slot_captured[kMaxFrameContexts] = {};
	bool render_target_slot_verified[kMaxFrameContexts] = {};
	bool video_out_get_resolved = false;	// sceVideoOutGet looked up (for verify_slot_target)

	std::atomic<flip_path> flip_owner{ flip_path::none };

	// detours...
	psutil::hook::manager detour_manager;

	// hooks...
	psutil::hook::detour sceGnmSubmitAndFlipCommandBuffer_d;
	psutil::hook::detour sceGnmSubmitAndFlipCommandBufferForWorkload_d;
	psutil::hook::detour sceVideoOutSubmitFlip_d;

	// Observers only: these never drive the overlay and never alter the submit, they
	// just get a look at the command buffers the game actually renders through.
	psutil::hook::detour sceGnmSubmitCommandBuffers_d;
	psutil::hook::detour sceGnmSubmitCommandBuffersForWorkload_d;

	// Wireframe draw-call hooks (see hooks/sce_gnm_wireframe.cpp).
	struct wireframe_detour_set
	{
		psutil::hook::detour drawIndex;
		psutil::hook::detour drawIndexAuto;
		psutil::hook::detour drawIndexIndirect;
		psutil::hook::detour drawOpaqueAuto;
		psutil::hook::detour drawIndexOffset;
		psutil::hook::detour drawIndexMultiInstanced;
		psutil::hook::detour drawIndirect;
		psutil::hook::detour drawIndexIndirectCountMulti;
		psutil::hook::detour drawIndirectCountMulti;
	};

public:
	wireframe_detour_set wireframe_detours;
	static render_context* instance_for_hooks() { return instance(); }

private:

	// minhook detour thunks — must be plain function pointers, so they stay static and
	// dispatch to the live instance via instance().
	static int sceGnmSubmitAndFlipCommandBuffers_h(uint32_t count, void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, void* ccbGpuAddrs[], uint32_t* ccbSizesInBytes, uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg);
	static int sceGnmSubmitAndFlipCommandBuffersForWorkload_h(int workloadId, uint32_t count, void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, void* ccbGpuAddrs[], uint32_t* ccbSizesInBytes, uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg);
	static int sceVideoOutSubmitFlip_h(uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg);

	static int sceGnmSubmitCommandBuffers_h(uint32_t count, void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, void* ccbGpuAddrs[], uint32_t* ccbSizesInBytes);
	static int sceGnmSubmitCommandBuffersForWorkload_h(uint64_t workload, uint32_t count, void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, void* ccbGpuAddrs[], uint32_t* ccbSizesInBytes);
};
