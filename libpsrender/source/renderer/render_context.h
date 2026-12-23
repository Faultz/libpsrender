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

	// True when running inside GnmCompositor (only libSceGnmDriver_sys is loaded).
	bool is_compositor() const { return compositor; }

	// One line: what gpu_memory_self_test() found at create ("" before it ran).
	const char* gpu_self_test_result() const { return self_test_line; }

	// What compositor_flip did with each flip, for diagnostics (read from any thread).
	struct compositor_counters
	{
		std::atomic<uint32_t> flips{ 0 };      // sceVideoOutSubmitFlip calls seen
		std::atomic<uint32_t> drawn{ 0 };      // ...with the overlay drawn
		std::atomic<uint32_t> blank{ 0 };      // index -1 (blank) or not ours to draw on
		std::atomic<uint32_t> no_submit{ 0 };  // nothing submitted since the last flip: a re-flip
		std::atomic<uint32_t> no_target{ 0 };  // no render target known for that buffer
		std::atomic<uint32_t> cached{ 0 };     // drawn with that buffer's target from an earlier frame
		std::atomic<uint32_t> mismatch{ 0 };   // target is not the buffer video out shows
		std::atomic<uint32_t> submits{ 0 };    // compositor submit calls, both kinds
		std::atomic<uint32_t> last_index{ 0 }; // display index of the latest flip

		// What the compositor does in frames where it does not flip (a game in front).
		std::atomic<uint32_t> plain_submits{ 0 };  // sceGnmSubmitCommandBuffers
		std::atomic<uint32_t> pid_submits{ 0 };    // sceGnmSysSubmitCommandBuffersWithPid
		std::atomic<uint32_t> proxy_calls{ 0 };    // sceGnmSysSubmitFlipHandleProxy
		std::atomic<uint64_t> proxy_ret{ 0 };      // ...its last return value
		std::atomic<uint64_t> proxy_last_us{ 0 };  // ...process time of the last call
		std::atomic<uint32_t> proxy_gap_us{ 0 };   // ...time between the last two calls

		// At each proxy call: did that frame's submit draw into one of the compositor's display
		// buffers (its PM4 render target is a buffer seen in an earlier real flip)?
		std::atomic<uint32_t> proxy_target_known{ 0 };  // yes: the target is display buffer N
		std::atomic<uint32_t> proxy_target_other{ 0 };  // a target, but not a known display buffer
		std::atomic<uint32_t> proxy_no_target{ 0 };     // the frame's submit showed no target
		std::atomic<uint32_t> proxy_target_index{ 0 };  // N, for the newest "yes"
		std::atomic<uint64_t> proxy_target_base{ 0 };   // base address of the newest target seen

		// Own flips at the proxy call (set_proxy_flip): flips we made and why one was not made.
		std::atomic<uint32_t> own_flips{ 0 };
		std::atomic<uint32_t> own_flip_failed{ 0 };     // sceVideoOutSubmitFlip refused it
		std::atomic<uint32_t> own_flip_no_frame{ 0 };   // this frame's submit drew into no known display buffer
		std::atomic<uint32_t> own_flip_no_buffer{ 0 };  // the on-screen buffer unknown, the same one, or a different size
		std::atomic<uint32_t> own_flip_no_draw{ 0 };    // the overlay frame did not reach the GPU
		std::atomic<int32_t>  own_flip_last_error{ 0 };
	};
	const compositor_counters& get_compositor_counters() const { return ccount; }

	// Compositor only, test switch: in frames where the compositor does not flip (a game in front, it
	// calls sceGnmSysSubmitFlipHandleProxy instead), flip a frame of our own: a clean copy of the
	// compositor's last frame, with the overlay drawn on it, into its other display buffer. Nothing
	// of the compositor's own composite is re-run. Off by default.
	void set_proxy_flip(bool on) { proxy_flip_enabled = on; }
	bool get_proxy_flip() const { return proxy_flip_enabled; }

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

	// ── Inserted frames (frame generation) ───────────────────────────────────
	// Asked for during the overlay callback, for this frame only (begin_frame() clears it):
	// the frame drawn into `target`, a display buffer the caller registered with VideoOut at
	// `display_index`, is shown for one vblank before the game's own frame. end_frame() draws
	// the overlay UI into it as well, and the GPU flip hooks then submit two flips: the
	// game's work and our overlay ending in a flip of `display_index` (with the game's
	// previous flipArg, so the flip status still names the frame before), then a flip of the
	// game's own buffer with its own arg. Only the sceGnmSubmitAndFlip* paths can do this.
	void request_inserted_flip(uint32_t display_index, const sce::Gnm::RenderTarget& target);

	// Which flip entry point drives the overlay (none until the first flip).
	flip_path current_flip_path() const { return flip_owner.load(); }

	// Frames shown with an inserted frame before them since start, and why the last
	// request was not honoured (null if it was).
	uint32_t    inserted_flips() const { return inserted_count; }
	const char* inserted_status() const { return inserted_why; }

	// The game's flipArg on its last flip.
	int64_t last_game_flip_arg() const { return last_flip_arg; }

private:
	bool create_device();

	// Once, at create: the GPU runs a command buffer from the onion pool that writes a value into
	// the garlic pool, and the CPU checks it arrives. Shows the pools work for the GPU, which is the
	// open question when they are flexible memory (see render_context_base::create_allocators).
	void gpu_memory_self_test();
	char self_test_line[192] = {};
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

	// Hooks one export of the loaded Gnm driver (gnm_dispatch's module, so libSceGnmDriver_sys in
	// the compositor). False, and `out` untouched, if the driver does not export it.
	bool install_driver_hook(const char* name, void* thunk, psutil::hook::detour& out);

	// ── GnmCompositor ────────────────────────────────────────────────────────
	// The process only has libSceGnmDriver_sys (see gnm/gnm_dispatch.h). The compositor's frame is
	// sceGnmSubmitCommandBuffers (its composite, drawn into the display buffer), a wait for that
	// submit's EOP, then sceVideoOutSubmitFlip (vsync, flipArg 0). So the overlay goes the
	// own_submit way: the flip hook draws into the buffer about to be flipped, waits for it, and
	// forwards the flip. The display index is not a slot index here (two buffers per output
	// resolution, registered at a per-resolution base index), so slots simply rotate and each
	// flip's target comes from that frame's composite submit.
	bool compositor = false;
	bool overlay_submitting = false;    // our own overlay submit is in flight: the observers skip it
	uint32_t compositor_frames = 0;
	compositor_counters ccount;
	std::atomic<uint32_t> submits_since_flip{ 0 };

	// Each display buffer's render target, once seen in a composite submit. The compositor does
	// not always draw its composite in a way the PM4 scan recognises (and not every frame's submit
	// goes through the plain sceGnmSubmitCommandBuffers we observe), so a flip without a fresh
	// capture uses the one from an earlier frame of the same buffer.
	static constexpr uint32_t kMaxDisplayIndex = 16;
	sce::Gnm::RenderTarget display_targets[kMaxDisplayIndex];
	bool display_target_known[kMaxDisplayIndex] = {};
	int compositor_flip(uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg);

	// ── Own flips at the proxy call (set_proxy_flip) ──
	// The compositor double-buffers: a real composite goes into base + toggle and is flipped, and the
	// toggle only moves on a flip (GnmCompositor sub_97F0). With a game in front it still composites
	// every frame, into the buffer of its pair that is NOT on screen, and just does not flip it (seen
	// on HW: every proxy frame's submit drew into the same known display buffer). So in such a frame
	// the fresh composite is copied into the buffer that IS on screen (the one it flipped last, which
	// it does not draw into until its next flip), the overlay is drawn there and that buffer is
	// flipped again. The compositor's own buffer is only read, never written.
	//
	// Drawing into the buffer on screen made the overlay flicker (it is missing between the copy and
	// the draw), so the copy goes into a pair of display buffers of our own instead, registered with
	// video out at free indices, alternated, so the one we draw into is never the one shown.
	bool     proxy_flip_enabled = false;
	uint32_t last_real_index = UINT32_MAX;      // the compositor's newest real flip
	bool     own_submit_ok = false;             // end_frame() handed this frame's overlay to the GPU

	off_t    own_phys[2] = { -1, -1 };         // direct memory of our two display buffers
	void*    own_va[2] = {};
	size_t   own_size = 0;
	sce::Gnm::RenderTarget own_targets[2];
	int      own_group = -1;                    // sceVideoOutRegisterBuffers' result
	int      own_first_index = -1;
	uint32_t own_next = 0;                      // which of the two to draw next
	uintptr_t own_offset = 0;                   // our buffers' (and the compositor's) offset within 2 MB
	bool     own_failed = false;                // could not be set up: own flips stay off
	char     own_status[160] = "not set up yet";
public:
	const char* own_flip_status() const { return own_status; }
private:
	bool     ensure_own_buffers(const sce::Gnm::RenderTarget& like);
	void     release_own_buffers();

	// One copy put at the start of the next frame's overlay command buffer (begin_frame), after a
	// wait for all earlier GPU work, blocking, so the overlay is drawn over its result.
	struct dma_copy { void* dst = nullptr; const void* src = nullptr; size_t bytes = 0; };
	dma_copy pre_copy;

	// The corrected copy (own_copy_linearize): instead of the raw byte copy, the compositor's frame is
	// drawn as the first thing of the overlay, through an sRGB view of it with blending off, so one
	// level of sRGB encoding comes off on the way. Its composite is washed out on HW when a game is in
	// front (it is not normally shown then), consistent with being encoded once too often.
	bool own_copy_linearize = true;
	bool pre_flush = false;                     // begin_frame: wait for all earlier GPU work first
	bool blit_pending = false;
	sce::Gnm::Texture blit_texture;
public:
	void set_own_copy_linearize(bool on) { own_copy_linearize = on; }
	bool get_own_copy_linearize() const { return own_copy_linearize; }
private:

	void proxy_flip();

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

	// See request_inserted_flip().
	bool                   insert_requested = false;
	uint32_t               insert_index = 0;
	sce::Gnm::RenderTarget insert_target;
	bool                   insert_broken = false;    // the game's own flip once failed after ours: never again
	uint32_t               inserted_count = 0;
	const char*            inserted_why = nullptr;
	int64_t                last_flip_arg = 0;
	bool                   have_last_flip_arg = false;

	// Flip-only command buffers for the game's frame after an inserted one: nothing but the
	// prepareFlip() packet. A ring, each freed by the label its flip writes.
	static constexpr uint32_t kFlipDcbs = 8;
	static constexpr uint32_t kFlipDcbDwords = 128;
	uint32_t*          flip_dcb_memory = nullptr;
	volatile uint64_t* flip_dcb_labels = nullptr;   // 1 while that buffer's flip is pending
	uint32_t           flip_dcb_next = 0;

	// Submits game work + overlay flipping `insert_index`, then the game's flip. Returns the
	// result to hand back to the game; false in `done` if nothing was submitted (the caller
	// then goes the normal way).
	template <typename SubmitFlip>
	int submit_with_insert(SubmitFlip submit, uint32_t count, void* dcbs[], uint32_t* sizes, void* ccbs[], uint32_t* ccb_sizes,
		uint32_t display_index, int64_t flip_arg, bool& done);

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

	// Compositor only, and only counted: the compositor submits part of each frame (work it runs
	// for other processes) through this. Those buffers are never scanned.
	psutil::hook::detour sceGnmSysSubmitCommandBuffersWithPid_d;
	psutil::hook::detour sceGnmSysSubmitFlipHandleProxy_d;   // compositor only, counted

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
	static int sceGnmSysSubmitCommandBuffersWithPid_h(uint32_t pid, uint32_t count, void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, void* ccbGpuAddrs[], uint32_t* ccbSizesInBytes);
	// The compositor calls it with no arguments (and on 9.00 the export is an empty function
	// returning 0); every argument register is passed through anyway, in case another firmware
	// takes some.
	static uint64_t sceGnmSysSubmitFlipHandleProxy_h(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f);
};
