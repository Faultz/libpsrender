#include "render_context_agc.h"

// SDK stubs this file calls; linked only when this object is (see libpsutil.h).
// Matches the Prospero SDK sample's link_libraries_agc.h: Debug needs the _debug_nosubmission static Agc libs.
#pragma comment(lib, "libSceAgcDriver_stub_weak.a")
#pragma comment(lib, "libSceAgc_stub_weak.a")
#pragma comment(lib, "libSceVideoOut_stub_weak.a")
#ifdef _DEBUG
#pragma comment(lib, "libSceAgc_debug_nosubmission.a")
#pragma comment(lib, "libSceAgcCore_debug_nosubmission.a")
#pragma comment(lib, "libSceAgcGpuAddress_debug_nosubmission.a")
#else
#pragma comment(lib, "libSceAgc.a")
#pragma comment(lib, "libSceAgcCore.a")
#pragma comment(lib, "libSceAgcGpuAddress.a")
#endif

#include "imgui_layer.h"
#include "debug_overlay.h"

// libSceAgc.a internals that sce::Agc::init() is built from (see init_agc_module below).
namespace sce { namespace Agc {
	SceError assignDefaults(uint32_t version);
	namespace Internal { SceError assignDefaults(uint32_t version); }
} }
extern "C" int sceAgcGetIsTrinityMode(bool* out);

namespace
{
	// The version sce::Agc::init() passes to assignDefaults() in SDK 13.000's libSceAgc.a
	// (and to sceAgcInit). Tied to the library we link: re-check it if ProsperoSdkVersion changes.
	constexpr uint32_t kAgcDefaultsVersion = 0xd;

	// What this PRX needs from sce::Agc::init(), without the part that belongs to the game.
	//
	// libSceAgc.a is linked statically, so this module has its own copy of the register-default
	// tables (every Cx/Sh/Uc struct's kDefault: placeholder offsets 0x10000000 until filled in)
	// and its own isTrinityMode() flag. Both have to be set up here; the game's init only set up
	// the game's copies. Without them every register written from our own structs (viewport,
	// blend, depth, masks, ...) lands at a bogus offset.
	//
	// sce::Agc::init() itself must NOT be called from an injected module: besides the above it
	// calls the driver's sceAgcInit(&g_defaultState, version), which registers a second set of
	// default GPU state with the driver, process-wide, on top of the game's. That is the game's
	// to own; after it the game crashed some time later. Leaving our g_defaultState at 0 makes
	// resetQueue() use the game's registration, as it did before init() was ever called.
	bool init_agc_module()
	{
		SceError res = sce::Agc::assignDefaults(kAgcDefaultsVersion);
		if (res == SCE_OK)
			res = sce::Agc::Internal::assignDefaults(kAgcDefaultsVersion);
		if (res != SCE_OK)
		{
			LOG_ERROR("agc: assignDefaults failed: 0x%08X\n", res);
			return false;
		}

		// Two file-static flags in init.cpp that only init() sets, both reachable through
		// isTrinityMode(), which reads them with RIP-relative compares:
		//   Release: cmpb $0, s_isTrinityMode(%rip); setne %al; ret
		//   Debug:   cmpl $0, s_initialized(%rip); jne ...; <assert>; cmpb $0, s_isTrinityMode(%rip); setne %al; ret
		// s_initialized exists only in the debug (_debug_nosubmission) library, where every Agc call
		// asserts on it ("sce::Agc::init() must be called before using any other Agc functionality")
		// and the assert kills the game. s_isTrinityMode (PS5 Pro) is read by Core's render-target
		// and texture encoders.
		const uint8_t* fn = reinterpret_cast<const uint8_t*>(&sce::Agc::isTrinityMode);
		auto rip_target = [](const uint8_t* insn) {
			int32_t disp;
			memcpy(&disp, insn + 2, sizeof(disp));
			return const_cast<uint8_t*>(insn) + 7 + disp; // both compares are 7 bytes long
		};

		bool trinity = false;
		const bool want_trinity = sceAgcGetIsTrinityMode(&trinity) == SCE_OK && trinity;
		bool set_initialized = false, set_trinity = !want_trinity;

		for (int i = 0; i < 0x60 && !(set_initialized && set_trinity); i++)
		{
			const uint8_t* p = fn + i;

			// cmpl $0, s_initialized(%rip); jne
			if (!set_initialized && p[0] == 0x83 && p[1] == 0x3d && p[6] == 0x00 && p[7] == 0x75)
			{
				*reinterpret_cast<volatile uint32_t*>(rip_target(p)) = 1;
				set_initialized = true;
			}
			// cmpb $0, s_isTrinityMode(%rip); setne %al
			else if (!set_trinity && p[0] == 0x80 && p[1] == 0x3d && p[6] == 0x00 && p[7] == 0x0f && p[8] == 0x95)
			{
				*reinterpret_cast<volatile bool*>(rip_target(p)) = true;
				set_trinity = true;
			}
		}

		if (want_trinity && !set_trinity)
			LOG_WARNING("agc: running on PS5 Pro but couldn't set this module's isTrinityMode flag\n");
#ifdef _DEBUG
		if (!set_initialized)
			LOG_WARNING("agc: couldn't set the debug Agc library's s_initialized flag; Agc asserts may fire\n");
#endif

		return true;
	}
}

eqevent_agc::~eqevent_agc()
{
}

void eqevent_agc::create(const std::string& name)
{
	SceKernelEqueue event_queue;
	auto res = sceKernelCreateEqueue(&event_queue, name.data());
	if (res < 0)
	{
		LOG_ERROR("failed to create event queue: 0x%08X\n", res);
		return;
	}

	this->equeue = event_queue;
	this->name = name;
}

void eqevent_agc::release()
{
	if (!equeue)
		return;

	sceKernelDeleteEqueue(equeue);
	equeue = nullptr;
}

bool eqevent_agc::wait()
{
	if (!equeue)
		return false;

	SceKernelEvent ev;
	int num;
	sceKernelWaitEqueue(equeue, &ev, 1, &num, nullptr);
	return true;
}

bool render_context_agc::create(uint32_t flags_, std::function<void(int)> user_callback_, std::function<void(ImGuiIO&)> load_fonts_cb)
{
	if (is_initialized())
		return false;

	// Publish this instance to the static hook thunks and the ImGui platform backend
	// before anything below needs to reach it.
	s_active = this;

	// PM4 discovery is the default. On AGC it's purely additive — sceVideoOutRegisterBuffers2
	// stays the primary source; the PM4 submit observer is the fallback that makes late
	// attach (after the game already registered its buffers) work. There's no fragile
	// struct-offset path on AGC to opt out to, so no LegacyVideoOut equivalent here.
	flags = flags_ | UsePm4RenderTarget;
	user_callback = user_callback_;

	// Undo a partial create() (before ImGui and the hooks exist). Failures after that point go
	// through release(), which handles the rest.
	auto fail = [this]() -> bool
	{
		eop_event_queue.release();
		release_contexts();
		release_allocators();
		texture_agc::allocator = nullptr;
		user_callback = nullptr;
		s_active = nullptr;
		flags = 0;
		return false;
	};

	// This module's own AGC register tables. Not sce::Agc::init(): see init_agc_module().
	if (!init_agc_module())
		return fail();

	// Keep the footprint small: every byte here is direct memory taken out of the game's budget
	// (an open-world title streams into it; 50 MB pools stalled GTA VI's streaming once the
	// player drove away). Garlic: font texture, vertex/index buffers, labels. Onion: the ImGui
	// heap, shader copies and the per-frame command buffers (see create_contexts()).
	if (!create_allocators(6_MB, 12_MB))
		return fail();

	texture_agc::allocator = garlic_memory_allocator;

	debug_ctx.frame_fps_history.resize(120, 0.0f);
	debug_ctx.last_frame_time = sceKernelGetProcessTime();

	target_count = kMaxFrameContexts;

	if (!create_contexts())
		return fail();

	curr_frame_index = 0;
	curr_frame_context = frame_contexts[0];
	current_dcb = curr_frame_context->dcb;

	if (flags & FunctionImGui)
		psrender::imgui_layer::init(load_fonts_cb);

	flags |= StateRunning;

	auto sce_video_out_handle = sceKernelLoadStartModule("libSceVideoOut.sprx", 0, nullptr, 0, nullptr, nullptr);
	if (sce_video_out_handle < 0)
	{
		LOG_ERROR("failed to load sce video out library: 0x%08X\n", sce_video_out_handle);
		release();
		return false;
	}

	// Unlike Gnm, Agc submission and flip are separate calls (see render_context_agc.h)
	// so sceVideoOutSubmitFlip is the only hook needed to drive the overlay — there's
	// no flip-integrated submit call to observe or inject into.
	if (detour_manager.create("sceVideoOutSubmitFlip", "libSceVideoOut.sprx", "sceVideoOutSubmitFlip", sceVideoOutSubmitFlip_h, false))
	{
		sceVideoOutSubmitFlip_d = *detour_manager.get("sceVideoOutSubmitFlip");
		sceVideoOutSubmitFlip_d.enable();
	}

	if (detour_manager.create("sceVideoOutRegisterBuffers2", "libSceVideoOut.sprx", "sceVideoOutRegisterBuffers2", sceVideoOutRegisterBuffers2_h, false))
	{
		sceVideoOutRegisterBuffers2_d = *detour_manager.get("sceVideoOutRegisterBuffers2");
		sceVideoOutRegisterBuffers2_d.enable();
	}

	// GPU-side flips (sceAgcDcbSetFlip) — the per-frame present path for titles that don't
	// call sceVideoOutSubmitFlip every frame.
	auto sce_agc_handle = sceKernelLoadStartModule("libSceAgc.sprx", 0, nullptr, 0, nullptr, nullptr);
	if (sce_agc_handle < 0)
		LOG_WARNING("failed to load libSceAgc: 0x%08X\n", sce_agc_handle);
	if (detour_manager.create("sceAgcDcbSetFlip", "libSceAgc.sprx", "sceAgcDcbSetFlip", sceAgcDcbSetFlip_h, false))
	{
		sceAgcDcbSetFlip_d = *detour_manager.get("sceAgcDcbSetFlip");
		sceAgcDcbSetFlip_d.enable();
	}

	if (flags & UsePm4RenderTarget)
	{
		if (detour_manager.create("sceAgcDriverSubmitCommandBuffer", "libSceAgcDriver.sprx", "sceAgcDriverSubmitCommandBuffer", sceAgcDriverSubmitCommandBuffer_h, false))
		{
			sceAgcDriverSubmitCommandBuffer_d = *detour_manager.get("sceAgcDriverSubmitCommandBuffer");
			sceAgcDriverSubmitCommandBuffer_d.enable();
		}
	}

	// Most titles registered their scan-out buffers before this module loaded, so the
	// RegisterBuffers2 hook above never fires for them. Find the registration in memory
	// instead (scanout/scanout_scan_agc.h), off the game's threads.
	scan_stop = false;
	scan_ready = false;
	scan_thread = std::make_unique<psutil::thread>(&render_context_agc::scan_thread_entry, "psrender scanout scan", this);

	return true;
}

void render_context_agc::scan_thread_entry(void* arg)
{
	auto* self = static_cast<render_context_agc*>(arg);

	// A title that registers after load is caught by the hook; one that registered before is
	// already there. Retry for a while in case this module loaded in between (mid-boot).
	constexpr int kAttempts = 30;
	for (int attempt = 0; attempt < kAttempts && !self->scan_stop; attempt++)
	{
		if (self->scanout_buffers[0].captured)
			return; // the hook (or renderer::set_scanout_buffers) already provided them

		// Log candidates on the first and last attempts only.
		const bool verbose = attempt == 0 || attempt == kAttempts - 1;
		scanout_scan::result found;
		if (scanout_scan::find(found, verbose))
		{
			self->scan_result = found;
			self->scan_ready.store(true, std::memory_order_release);
			return;
		}

		for (int slept = 0; slept < 1000 && !self->scan_stop; slept += 100)
			psutil::thread::sleep(100);
	}

	if (!self->scan_stop && !self->scanout_buffers[0].captured)
		LOG_WARNING("agc: scan-out buffers not found in memory; relying on PM4 discovery\n");
}

// On the flip thread, before the overlay frame is recorded: hand a finished scan to
// on_register_buffers, the same path the RegisterBuffers2 hook uses.
void render_context_agc::apply_scan_result()
{
	if (!scan_ready.load(std::memory_order_acquire))
		return;
	scan_ready.store(false, std::memory_order_relaxed);

	const auto& r = scan_result;
	if (scanout_buffers[0].captured)
	{
		// Already known from elsewhere: report whether the scan agrees (used to validate the
		// scan against titles whose buffers are known some other way).
		bool same = r.attribute.width == scanout_buffers[0].width && r.attribute.height == scanout_buffers[0].height;
		for (int32_t i = 0; i < r.count && i < (int32_t)kMaxFrameContexts; i++)
			same &= !scanout_buffers[i].captured || scanout_buffers[i].data == r.buffers[i].data;
		LOG_INFO("agc: scan-out scan %s the registered buffers\n", same ? "matches" : "DOES NOT match");
		return;
	}

	on_register_buffers(0, 0, r.buffers, r.count, &r.attribute, 0);
}

void render_context_agc::release()
{
	if (!is_initialized())
		return;

	if (flags & StateDestroying)
		return;

	// From here on the thunks only forward to the originals (they all check StateDestroying
	// before touching the overlay), and begin_frame()/end_frame() refuse to record.
	flags |= StateDestroying;

	// The scan thread only reads module memory and scanout_buffers, but stop it before any of
	// that state is reset below.
	scan_stop = true;
	scan_thread.reset(); // joins
	scan_ready = false;

	// Order matters. Freeing anything while a game thread is still inside one of our thunks
	// crashes the game, and so does freeing memory the GPU is still going to read — which on
	// AGC includes memory the *game's* command buffers point at: every injected frame left a
	// JumpMode::kCall into our frame DCB (which in turn reads our shaders, vertex/index buffers
	// and font texture) in a game DCB that may not have executed yet.
	//  1. no new calls into the thunks (and so no new calls injected into game DCBs);
	disable_hooks();
	//  2. no thread still inside one;
	if (!wait_for_hooks(2000000))
		LOG_WARNING("agc: a hooked call did not return within 2 s; releasing anyway\n");
	//  3. the GPU done with every overlay DCB already called from the game's stream;
	const bool gpu_idle = wait_for_gpu(1000000);
	//  4. only now can the trampolines go.
	release_hooks();

	if (flags & FunctionImGui)
	{
		LOG_INFO("destroying imgui context (agc)\n");

		psrender::imgui_layer::shutdown();
	}

	eop_event_queue.release();
	release_contexts();

	if (gpu_idle)
	{
		release_allocators();
	}
	else
	{
		// A game DCB that calls into our memory is still queued (or the game dropped it without
		// executing it — we can't tell which). Unmapping now would turn a stale call into a GPU
		// page fault, which takes the whole game down; leaking the pools is the safe choice.
		LOG_WARNING("agc: overlay command buffers still pending on the GPU; leaking GPU memory pools instead of unmapping them\n");
		garlic_memory_allocator = nullptr;
		onion_memory_allocator = nullptr;
	}

	texture_agc::allocator = nullptr;

	for (auto& target : scanout_buffers)
		target = agc_scanout_buffer{};
	has_captured_render_target = false;
	video_out_handle = 0;
	inject_mode = false;
	dcb_ready = false;
	last_flip_end = nullptr;
	user_callback = nullptr;

	s_active = nullptr;

	// Clear StateRunning/StateDestroying so create() can run again on this instance.
	flags = 0;

	LOG_INFO("render context (agc) cleanup done!\n");
}

void render_context_agc::disable_hooks()
{
	psutil::hook::detour* detours[] =
	{
		&sceVideoOutSubmitFlip_d,
		&sceVideoOutRegisterBuffers2_d,
		&sceAgcDcbSetFlip_d,
		&sceAgcDriverSubmitCommandBuffer_d,
	};

	for (psutil::hook::detour* d : detours)
		if (d->is_created())
			d->disable();
}

bool render_context_agc::wait_label(volatile uint64_t* label, uint32_t timeout_us)
{
	const uint64_t start = sceKernelGetProcessTime();
	while (static_cast<uint64_t>(*label) != label_free)
	{
		if (sceKernelGetProcessTime() - start > timeout_us)
			return false;
		sceKernelUsleep(100);
	}
	return true;
}

bool render_context_agc::wait_for_gpu(uint32_t timeout_us)
{
	// end_frame() marks a slot label_active before its DCB can be called from the game's
	// stream, and our DCB's last packet is the EOP that sets it back to label_free. So once
	// every slot reads free, every call already injected has run to completion. A slot that
	// never retires means the game hasn't executed (or discarded) the DCB holding the call.
	bool idle = true;
	for (uint32_t i = 0; i < kMaxFrameContexts; i++)
	{
		auto* frame = frame_contexts[i];
		if (frame && frame->context_label && !wait_label(frame->context_label, timeout_us))
		{
			LOG_WARNING("agc: overlay slot %u did not retire within %u ms\n", i, timeout_us / 1000);
			idle = false;
		}
	}

	// The EOP label is written when our DCB's work reaches end of pipe; give the command
	// processor a moment to return from the call into the game's DCB before the memory goes.
	if (idle)
		sceKernelUsleep(16000);

	return idle;
}

bool render_context_agc::begin_frame(int flip_index)
{
	if (!is_initialized() || (flags & StateDestroying))
		return false;

	if (flip_index < 0 || flip_index >= target_count)
	{
		static bool s_logged = false;
		if (!s_logged) { s_logged = true; LOG_WARNING("agc: begin_frame: flip index %d out of range (%u)\n", flip_index, target_count); }
		return false;
	}

	dcb_ready = false;

	// Inject mode: this slot's DCB may still be queued in (or executing from) the game's
	// stream from a previous frame. Its EOP label says when the GPU is done with it; if it
	// isn't yet, skip the overlay for this frame rather than overwrite live commands or spin.
	if (inject_mode && *frame_contexts[flip_index]->context_label != label_free)
		return false;

	curr_frame_index = flip_index;
	curr_frame_context = frame_contexts[curr_frame_index];
	current_dcb = curr_frame_context->dcb;

	current_dcb->resetBuffer();

	// Rough equivalent of Gnmx's initializeDefaultHardwareState()/ ...ToDefaultContextState()
	// on native Agc — there's no single named call for it, see baselayer.h's
	// suspendPoint() docs, which describe this same flag combination as "equivalent to
	// resetQueue(ResetQueueOp::kAllAccessible)".
	if (!skip_reset_queue)
		current_dcb->resetQueue(sce::Agc::ResetQueueOp::kCxState | sce::Agc::ResetQueueOp::kShState | sce::Agc::ResetQueueOp::kUcState);

	// Don't render into a buffer still being scanned out — this is Agc's own
	// replacement for the GNM pattern of CPU-stalling on a completion label between
	// frames (see the "no stall()/context_label" note in render_context_agc.h); it's a
	// GPU-side wait inserted into this frame's own command stream, no CPU spin needed.
	// In inject mode the game's own stream already waited on this buffer before rendering it.
	if (video_out_handle && !inject_mode)
		current_dcb->waitUntilSafeForRendering(video_out_handle, curr_frame_index);

	auto& target = scanout_buffers[curr_frame_index];

	// UsePm4RenderTarget's capture is a fallback, not a replacement: sceVideoOutRegisterBuffers2
	// (when it fires before this module attaches) gives an exact per-slot address, so prefer
	// it when available. When it isn't — the late-injection case this flag exists for — bind
	// the most recently scanned CxRenderTarget directly, register-for-register, straight from
	// the game's own PM4 stream. No RenderTargetSpec round-trip needed here: unlike the
	// registerBuffers2 path (which only knows width/height/format and has to reconstruct a
	// CxRenderTarget from scratch), the PM4 scan already recovered the game's actual register
	// values, tiling mode and all.
	if ((flags & UsePm4RenderTarget) && !target.captured && has_captured_render_target)
	{
		for (uint32_t i = 0; i < sizeof(captured_render_target) / sizeof(sce::Agc::CxRegister); i++)
			current_dcb->setCxRegisterDirect(((sce::Agc::CxRegister*)&captured_render_target)[i]);
	}
	else
	{
		if (!target.captured)
		{
			static bool s_logged = false;
			if (!s_logged) { s_logged = true; LOG_WARNING("agc: begin_frame: no render target yet (no RegisterBuffers2 capture, no PM4 capture)\n"); }
			return false;
		}

		// CxRenderTarget is a plain Cx register block, same as CxViewport/CxRenderTargetMask
		// below — bound the same way (setCxRegisterDirect over each dword), not via a
		// dedicated "setRenderTargets" call.
		// Let Agc derive format, swizzle and tile mode from the exact attribute VideoOut was
		// given (scan-out buffers are normally TILE, not linear, and a VideoOut pixelFormat is
		// not an Agc TypedFormat). ImGui outputs sRGB-encoded colours, so ask for kSrgb first
		// (avoids hardware double-encoding on *_SRGB buffers); HDR formats may only accept kLinear.
		sce::Agc::CxRenderTarget cxTarget;
		sce::Agc::Core::RenderTargetSpec spec;
		spec.init();
		SceError tr = sce::Agc::Core::translate(&spec, &target.attribute, sce::Agc::Core::Colorimetry::kSrgb);
		if (tr != SCE_OK)
			tr = sce::Agc::Core::translate(&spec, &target.attribute, sce::Agc::Core::Colorimetry::kLinear);

		// translate() fills format/size/tiling only; initialize() rejects a null data address
		// (or a null DCC address when the attribute enables DCC), so set them on the spec.
		if (tr == SCE_OK)
		{
			spec.setDataAddress(target.data);
			if (target.metadata)
				spec.setDccAddress(target.metadata);
			tr = sce::Agc::Core::initialize(&cxTarget, &spec);
		}

		if (tr != SCE_OK)
		{
			static bool s_logged = false;
			if (!s_logged) { s_logged = true; LOG_ERROR("agc: begin_frame: can't build render target from VideoOut attribute (0x%08X, format 0x%016llX, data 0x%p)\n", tr, (unsigned long long)target.pixel_format, target.data); }
			return false;
		}

		for (uint32_t i = 0; i < sizeof(cxTarget) / sizeof(sce::Agc::CxRegister); i++)
			current_dcb->setCxRegisterDirect(((sce::Agc::CxRegister*)&cxTarget)[i]);
	}

	sce::Agc::CxRenderTargetMask rtMask;
	rtMask.init().setMask(0, 0xf);
	current_dcb->setCxRegisterDirect(*(sce::Agc::CxRegister*)&rtMask);

	uint32_t viewport_width = 0, viewport_height = 0;
	if (!get_display_size(viewport_width, viewport_height))
	{
		static bool s_logged = false;
		if (!s_logged) { s_logged = true; LOG_WARNING("agc: begin_frame: get_display_size failed\n"); }
		return false;
	}

	static bool s_first_frame = false;
	if (!s_first_frame) { s_first_frame = true; LOG_INFO("agc: first overlay frame %ux%u (index %d)\n", viewport_width, viewport_height, flip_index); }

	// Full screen viewport: transform + viewport scissor + screen scissor + guard band (the
	// old code wrote only the first dword of a bare CxViewport and a screen scissor, leaving
	// the viewport scissor at its boot default).
	sce::Agc::Core::CxScreenViewport viewport;
	sce::Agc::Core::setupScreenViewport(&viewport, 0, 0, viewport_width, viewport_height, 1.0f, 0.0f);
	for (uint32_t i = 0; i < sizeof(viewport) / sizeof(sce::Agc::CxRegister); i++)
		current_dcb->setCxRegisterDirect(((sce::Agc::CxRegister*)&viewport)[i]);

	return true;
}

void render_context_agc::update_frame()
{
	if (!is_initialized() || (flags & StateDestroying))
		return;

	if (flags & FunctionImGui)
	{
		psrender::imgui_layer::new_frame();

		if (flags & FunctionRenderDebug)
		{
			ImGui::Begin("Render Info (AGC)");
			psrender::debug_overlay::draw_perf(debug_ctx, curr_frame_index);

			ImGui::Separator();

			auto& target = scanout_buffers[curr_frame_index];
			if (target.captured)
			{
				ImGui::Text("Width: %dx%d", target.width, target.height);
				ImGui::Text("Pixel Format: 0x%016llX", (unsigned long long)target.pixel_format);
			}
			else
			{
				ImGui::TextDisabled("Width: <none registered yet>");
			}

			ImGui::End();
		}
	}
}

void render_context_agc::end_frame()
{
	if (!is_initialized() || (flags & StateDestroying))
		return;

	if (flags & FunctionImGui)
	{
		ImGui::Render();
		ImGui_ImplAgc_RenderDrawData(ImGui::GetDrawData(), current_dcb);
	}

	// Completion label: written once the overlay's pixels are in memory (CB data + GL2 written
	// back), so the flip hook can hold the flip until then.
	auto* label = reinterpret_cast<const volatile sce::Agc::Label*>(curr_frame_context->context_label);
	current_dcb->queueEndOfPipeAction(sce::Agc::EndOfPipeCbDbAction::kWritebackCbDbData, sce::Agc::GcrCntl::kGl2Writeback,
		sce::Agc::CachePolicy::kBypass, label, sce::Agc::EndOfPipeData::kImmediate64b, label_free);

	dcb_ready = true;

	*curr_frame_context->context_label = label_active;

	// Inject mode: the sceAgcDcbSetFlip hook makes the game's DCB call this one; no submit.
	if (inject_mode)
		return;

	auto result = sce::Agc::submitGraphics(sce::Agc::GraphicsQueue::kNormal, current_dcb->getSubmitPointer(), current_dcb->getSubmitSize());
	if (result != SCE_OK)
	{
		*curr_frame_context->context_label = label_free;
		LOG_ERROR("agc: submitGraphics failed: 0x%08X\n", result);
	}
}

void render_context_agc::stall()
{
	// sceVideoOutSubmitFlip is a CPU call and does not wait for the GPU: forwarding it while the
	// overlay is still being drawn shows a frame without (or with half) the overlay as soon as
	// vsync is off. Wait for the overlay's completion label first (bounded: never hang the
	// game's present thread). waitUntilSafeForRendering() in begin_frame() is the other half:
	// it keeps the overlay off a buffer that is still on screen.
	if (!curr_frame_context)
		return;

	const uint64_t start = sceKernelGetProcessTime();
	while (static_cast<uint64_t>(*curr_frame_context->context_label) != label_free)
	{
		if (sceKernelGetProcessTime() - start > 100000)
		{
			LOG_WARNING("agc: overlay did not complete within 100 ms\n");
			return;
		}
		sceKernelUsleep(20);
	}
}

bool render_context_agc::get_display_size(uint32_t& out_width, uint32_t& out_height)
{
	auto& target = scanout_buffers[curr_frame_index];
	if (target.captured)
	{
		out_width = target.width;
		out_height = target.height;
		return true;
	}

	// Same fallback as begin_frame(): no registerBuffers2 capture for this slot, so fall
	// back to whatever the PM4 scan most recently turned up.
	if ((flags & UsePm4RenderTarget) && has_captured_render_target)
	{
		sce::Agc::Core::RenderTargetSpec spec;
		if (sce::Agc::Core::translate(&spec, &captured_render_target) == SCE_OK)
		{
			out_width = spec.getWidth();
			out_height = spec.getHeight();
			return true;
		}
	}

	return false;
}

void render_context_agc::on_register_buffers(int32_t setIndex, int32_t bufferIndexStart, const SceVideoOutBuffers* buffers, int32_t bufferNum, const SceVideoOutBufferAttribute2* attribute, int32_t category)
{
	for (int32_t i = 0; i < bufferNum; i++)
	{
		uint32_t slot = (uint32_t)(bufferIndexStart + i);
		if (slot >= kMaxFrameContexts)
			continue;

		auto& target = scanout_buffers[slot];
		target.data = (void*)buffers[i].data;
		target.metadata = (void*)buffers[i].metadata;
		target.width = attribute->width;
		target.height = attribute->height;
		target.pixel_format = attribute->pixelFormat;
		target.attribute = *attribute;
		target.captured = true;

		LOG_INFO("agc: registered scan-out buffer %u -> %ux%u @ 0x%p\n", slot, target.width, target.height, target.data);
	}
}

bool render_context_agc::create_contexts()
{
	// A full ImGui frame is tens of KB of packets plus per-draw SRT data; 1 MB a slot is plenty.
	constexpr uint32_t k_command_buffer_size = 1_MB;

	// Kernel object names are limited to 31 chars + NUL (longer -> 0x8002003F ENAMETOOLONG).
	eop_event_queue.create("render ctx agc eop queue");

	for (uint32_t i = 0; i < kMaxFrameContexts; i++)
	{
		auto frame = new frame_context_agc();

		frame->cb_storage = onion_memory_allocator->allocate(k_command_buffer_size, sce::Agc::Alignment::kCommandBuffer, "agc draw command buffer");
		if (!frame->cb_storage)
		{
			LOG_ERROR("failed to allocate agc command buffer\n");
			delete frame;
			return false;
		}

		// Native Agc::DrawCommandBuffer::init() only takes a buffer and an
		// out-of-memory callback — unlike Gnmx::LightweightGfxContext there's no
		// separate resource buffer to allocate (see the note on cb_storage in
		// render_context_agc.h).
		frame->dcb = new sce::Agc::DrawCommandBuffer();
		frame->dcb->init(frame->cb_storage, k_command_buffer_size, nullptr, nullptr);

		frame->target = &scanout_buffers[i];

		// a full sce::Agc::Label (the EOP write in end_frame() targets one); m_value is at offset 0
		frame->context_label = reinterpret_cast<volatile uint64_t*>(garlic_memory_allocator->allocate(sizeof(sce::Agc::Label), 8, "agc context label"));
		*frame->context_label = label_free;

		frame_contexts[i] = frame;
	}

	return true;
}

void render_context_agc::release_hooks()
{
	detour_manager.clear();
}

void render_context_agc::release_contexts()
{
	for (auto& frame : frame_contexts)
	{
		if (frame)
		{
			if (frame->context_label)
				garlic_memory_allocator->free((void*)frame->context_label);
			if (frame->cb_storage)
				onion_memory_allocator->free(frame->cb_storage);
			delete frame->dcb;

			delete frame;
			frame = nullptr;
		}
	}

	curr_frame_context = nullptr;
	current_dcb = nullptr;
}
