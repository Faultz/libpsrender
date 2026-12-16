#pragma once

// AGC/Prospero counterpart of render_context.h (render_context.h). Same job — an
// injected overlay renderer that hooks a game's own submission path, captures its
// scan-out buffers, and draws an ImGui overlay into whichever buffer is about to be
// flipped — but rebuilt on Agc APIs instead of Gnm/Gnmx, since PS5 titles don't call
// any of the Gnm entry points render_context hooks.
//
// The two GPU submission models differ in a way that changes the hook shape, not just
// the types:
//   - Gnm has flip-integrated submit calls (sceGnmSubmitAndFlipCommandBuffers*) that
//     carry both the game's draw commands *and* the flip in one call, so render_context
//     can inject its own DCB into that same batch (see InjectDCB in render_context.h).
//   - Agc submission (sce::Agc::submitGraphics) and display (sceVideoOutSubmitFlip) are
//     fully decoupled: a game submits any number of command buffers, then separately
//     tells VideoOut to flip a previously-registered buffer index. There is no single
//     call that carries both, so there's nothing to inject an overlay DCB *into* — the
//     overlay instead submits its own command buffer (see SubmitSelf/RenderBeforeFlip
//     in render_context.h) from the sceVideoOutSubmitFlip hook, before forwarding to
//     the real flip. InjectDCB / UsePm4RenderTarget-style DCB scanning therefore don't
//     apply here; see render_target_agc.h for how the scan-out buffer is identified
//     instead (sceVideoOutRegisterBuffers2, not PM4 parsing).
//
// The flags/state genuinely shared with render_context (Gnm) — allocator ownership,
// ImGui lifecycle bits, frame/debug bookkeeping — live in render_context_base.h and
// this class inherits them (see that header's file comment for why plain, non-virtual
// inheritance is enough here). What's declared below is only the Agc-specific pieces:
// the scan-out buffer capture, the DrawCommandBuffer-based frame context, and the
// sceVideoOutSubmitFlip/sceVideoOutRegisterBuffers2 hooks.

#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <kernel.h>
#include <sys/dmem.h>

#include <agc.h>
#include <video_out.h>

#include <libpsutil.h>

#include "render_context_base.h"
#include "scanout/scanout_scan_agc.h"
#include <atomic>
#include <memory>

#include "imgui/backend/imgui_impl_prospero.h"
#include "imgui/backend/imgui_impl_agc.h"

#include "utils/texture_agc.h"

#include "pm4/pm4_render_target_agc.h"

// Agc doesn't need any of Gnm's flip-selection or DCB-injection bits (see the file
// comment above for why), but it does need its own version of UsePm4RenderTarget: same
// idea as render_context.h's (identify the game's own render target by scanning its
// submitted command buffers instead of relying on it registering scan-out buffers up
// front), but for a different reason here — see pm4_render_target_agc.h's file comment.
// A module attached to an already-running title never sees sceVideoOutRegisterBuffers2
// fire (it only ever fires once, early), so on_register_buffers() alone isn't reliable
// for late injection; this is the fallback/primary source for that case.
//
// Reuses the bit position render_context.h uses for its own UsePm4RenderTarget (1 << 11)
// — safe, since a build only ever includes one of render_context.h / render_context_agc.h.
enum render_flags_agc
{
	UsePm4RenderTarget = 1 << 11
};

// Mirrors SceVideoOutBuffers/SceVideoOutBuffer usage in render_context.h, but on AGC
// the equivalent state is populated directly from the arguments of
// sceVideoOutRegisterBuffers2 (see render_target_agc.cpp) rather than reverse
// engineered from a private driver struct, so there's no struct to shadow here — only
// what's needed to redraw with a target already known.
struct agc_scanout_buffer
{
	void*    data = nullptr;     // CxRenderTarget data address, as handed to sceVideoOutRegisterBuffers2
	void*    metadata = nullptr; // DCC metadata address, if compressed
	uint32_t width = 0;
	uint32_t height = 0;
	uint64_t pixel_format = 0;   // SceVideoOutBufferAttribute2::pixelFormat
	SceVideoOutBufferAttribute2 attribute{}; // full attribute, for Agc::Core::translate (tiling + format)
	bool     captured = false;
};

// label_active/label_free and RenderBeforeFlip/FunctionImGui/FunctionRenderDebug/
// StateRunning/StateDestroying/UnlockFps come from render_context_base.h — Agc doesn't
// currently need any platform-specific flag bits of its own (unlike render_context,
// which adds SubmitSelf/FlipModeVSync/InjectDCB/UsePm4RenderTarget for Gnm-only
// concepts — see the note at the top of this file for why those don't apply here).

struct frame_context_agc
{
	sce::Agc::DrawCommandBuffer* dcb;
	agc_scanout_buffer* target;
	volatile uint64_t* context_label;

	// Backing storage for dcb's command buffer. Unlike Gnmx::LightweightGfxContext,
	// native Agc::DrawCommandBuffer::init() takes no separate resource buffer — it
	// only takes an out-of-memory callback (see create_contexts() in
	// render_context_agc.cpp).
	void* cb_storage;
};

class eqevent_agc
{
public:
	eqevent_agc() = default;
	~eqevent_agc();
	void create(const std::string& name);
	void release();

	bool wait();

	SceKernelEqueue equeue = nullptr; // null until create() succeeds; release() is a no-op then
	std::string name;
};

// AGC (PS5) overlay backend. One instance, owned by psrender::renderer. See
// render_context_base.h for why the class is instance-based now and how the static hook
// thunks reach it (active()).
class render_context_agc : public render_context_base
{
public:
	render_context_agc() = default;

	bool create(uint32_t flags, std::function<void(int)> user_callback = nullptr, std::function<void(ImGuiIO&)> load_fonts_cb = nullptr) override;
	void release() override;

	bool begin_frame(int flip_index) override;
	void update_frame() override;
	void end_frame() override;

	void stall();

	uint32_t get_video_handle() { return video_out_handle; }

	bool get_display_size(uint32_t& out_width, uint32_t& out_height) override;

	sce::Agc::DrawCommandBuffer* get_current_context() { return current_dcb; }

	frame_context_agc* get_current_frame_context() { return curr_frame_context; }
	uint32_t get_current_frame_index() { return curr_frame_index; }

	// Called by the sceVideoOutRegisterBuffers2 hook (render_target_agc.cpp) as the
	// game registers its scan-out buffers — this is how render_context_agc learns
	// target width/height/format/addresses instead of scanning PM4/ACB.
	void on_register_buffers(int32_t setIndex, int32_t bufferIndexStart, const SceVideoOutBuffers* buffers, int32_t bufferNum, const SceVideoOutBufferAttribute2* attribute, int32_t category);

	// Largest render target seen in the most recent sce::Agc::submitGraphics() call,
	// reconstructed straight from the game's own PM4 stream (see
	// pm4_agc::find_largest_render_target) rather than from sceVideoOutRegisterBuffers2 —
	// works regardless of when this module attached. Only meaningful when create() was
	// called with UsePm4RenderTarget.
	bool get_captured_render_target(sce::Agc::CxRenderTarget& out) { if (!has_captured_render_target) return false; out = captured_render_target; return true; }

	// Diagnostic: skip the resetQueue() begin_frame() records at the top of every overlay frame.
	// In inject mode that reset runs inside the game's own command buffer, right before its flip.
	static inline bool skip_reset_queue = false;

private:
	bool create_contexts();

	// Teardown, in the order release() runs them (see there for why the order matters).
	// disable_hooks() restores the hooked prologues but keeps the trampolines, so a thread
	// already inside a thunk can still reach the original; release_hooks() frees them after.
	void disable_hooks();
	bool wait_for_gpu(uint32_t timeout_us);
	void release_hooks();
	void release_contexts();

	static bool wait_label(volatile uint64_t* label, uint32_t timeout_us);

	// The live AGC backend, for the static minhook thunks below. Set in create(), cleared
	// in release(). (render_context_base::active() holds the same pointer as the base type.)
	static render_context_agc* instance() { return static_cast<render_context_agc*>(active()); }

	// minhook detour thunks — must be plain function pointers, so they stay static and
	// dispatch to the live instance via instance().
	static int sceVideoOutSubmitFlip_h(uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg);
	static int32_t sceVideoOutRegisterBuffers2_h(int32_t handle, int32_t setIndex, int32_t bufferIndexStart, const SceVideoOutBuffers* buffers, int32_t bufferNum, const SceVideoOutBufferAttribute2* attribute, int32_t category, void* option);

	// GPU-side flip: many titles never call sceVideoOutSubmitFlip per frame — they write the
	// flip as a packet into their own DCB (DrawCommandBuffer::setFlip -> sceAgcDcbSetFlip) and
	// keep the GPU fed through a self-chaining ring, so neither the CPU flip hook nor a submit
	// hook sees the frame. Here the overlay is recorded into our own per-slot DCB and the game's
	// DCB gets a JumpMode::kCall into it right before the flip packet. See hooks/sce_agc.cpp.
	// Returns sce::Agc::MultiPacketAddress (a plain pointer).
	static void* sceAgcDcbSetFlip_h(void* dcb, uint32_t videoOutHandle, int32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg);

	// Observer only: scans the game's own command buffer and stashes what it finds as
	// captured_render_target. Never alters the submit itself. See hooks/sce_agc_pm4.cpp.
	// Unlike Gnm's sceGnmSubmitAndFlip* hooks, Agc's submitGraphics carries no
	// displayBufferIndex (submission and flip are fully decoupled — see the file comment
	// at the top of this header) so there's nothing to key a per-slot capture off of;
	// the most recently observed target is used directly instead, independent of
	// scanout_buffers[]'s slot indexing.
	//
	// This is the one real low-level submit entry point both sce::Agc::submitGraphics()
	// C++ overloads funnel through (confirmed via disassembly, not guessed — see the note
	// on the detour member below): it only ever carries a single command buffer per call,
	// so the multi-buffer overload must call it once per buffer, which means hooking just
	// this one function observes every DCB submitted through either overload.
	struct submit_command_buffer_info
	{
		const void* dcbGpuAddr;      // offset 0x0, 8 bytes
		uint32_t    dcbSizeInDwords; // offset 0x8, 4 bytes
		uint8_t     queueType;       // offset 0xC, 1 byte — internal queue/type discriminator, not interpreted here
	};
	static int64_t sceAgcDriverSubmitCommandBuffer_h(int64_t driverHandle, submit_command_buffer_info* info);

	void observe_submit(void* const dcbGpuAddrs[], const uint32_t dcbSizesInDwords[], uint32_t count);

	uint32_t curr_frame_index = 0;
	frame_context_agc* curr_frame_context = nullptr;
	sce::Agc::DrawCommandBuffer* current_dcb = nullptr;

	static constexpr uint32_t kMaxFrameContexts = 3;
	agc_scanout_buffer scanout_buffers[kMaxFrameContexts];
	frame_context_agc* frame_contexts[kMaxFrameContexts] = {};
	eqevent_agc eop_event_queue;

	uint32_t video_out_handle = 0;

	bool dcb_ready = false;

	// True while user_callback runs from the sceAgcDcbSetFlip hook: end_frame() then leaves
	// the frame DCB for the game's DCB to call instead of submitting it, and begin_frame()
	// skips any CPU/GPU waits (nothing in the game's DCB has executed yet).
	bool inject_mode = false;

	// Game DCB write pointer right after our last injected flip — a SetFlip issued back to
	// back with it (same frame, second video-out handle) must not draw the overlay twice.
	const void* last_flip_end = nullptr;

	sce::Agc::CxRenderTarget captured_render_target;
	bool has_captured_render_target = false;

	// Scan-out buffers registered before this module loaded, found in memory by a worker
	// thread (scanout/scanout_scan_agc.h) and applied on the flip thread by apply_scan_result().
	static void scan_thread_entry(void* arg);
	std::unique_ptr<psutil::thread> scan_thread;
	std::atomic<bool> scan_stop{ false };
	std::atomic<bool> scan_ready{ false };
	scanout_scan::result scan_result;

public:
	// Called from the flip hooks before the overlay frame is recorded.
	void apply_scan_result();
private:

	psutil::hook::manager detour_manager;

	psutil::hook::detour sceVideoOutSubmitFlip_d;
	psutil::hook::detour sceVideoOutRegisterBuffers2_d;
	psutil::hook::detour sceAgcDcbSetFlip_d;

	// libSceAgcDriver.sprx's low-level submit entry — confirmed via disassembly (see
	// submit_command_buffer_info above): both sce::Agc::submitGraphics() C++ overloads
	// funnel through this one function, one command buffer per call, so hooking it here
	// observes every DCB submitted through either overload.
	psutil::hook::detour sceAgcDriverSubmitCommandBuffer_d;
};
