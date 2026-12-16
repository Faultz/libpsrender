#include "../render_context_agc.h"

// SDK stubs this file calls; linked only when this object is (see libpsutil.h).
#pragma comment(lib, "libSceVideoOut_stub_weak.a")

// sceVideoOutRegisterBuffers2 is how a game hands VideoOut its scan-out buffers'
// addresses, dimensions and pixel format up front (see createScanoutBuffers() in the
// Prospero SDK sample, sampleutil/graphics/platform_agc/context_agc.cpp) — this is the
// AGC equivalent of the private SceVideoOutBuffers struct render_context.cpp reads on
// GNM, except it's a public, stable, documented call, so there's no PM4/ACB scanning
// needed to learn a slot's target (contrast with render_context.h's UsePm4RenderTarget
// path). Observe-only: never alters the call.
int32_t render_context_agc::sceVideoOutRegisterBuffers2_h(int32_t handle, int32_t setIndex, int32_t bufferIndexStart, const SceVideoOutBuffers* buffers, int32_t bufferNum, const SceVideoOutBufferAttribute2* attribute, int32_t category, void* option)
{
	render_context_base::hook_guard guard;
	auto* self = instance();

	if ((self->flags & StateDestroying) == 0)
		self->on_register_buffers(setIndex, bufferIndexStart, buffers, bufferNum, attribute, category);

	return self->sceVideoOutRegisterBuffers2_d.invoke<int32_t>(handle, setIndex, bufferIndexStart, buffers, bufferNum, attribute, category, option);
}

// Unlike Gnm, Agc submission (sce::Agc::submitGraphics) carries no flip — flipping a
// registered buffer is always this separate VideoOut call, so it's the only hook
// needed to drive the overlay (see the note at the top of render_context_agc.h).
int render_context_agc::sceVideoOutSubmitFlip_h(uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg)
{
	render_context_base::hook_guard guard;
	auto* self = instance();

	self->video_out_handle = videoOutHandle;

	if (self->flags & UnlockFps)
		flipMode = SCE_VIDEO_OUT_FLIP_MODE_VSYNC;

	// Our own frame's command buffer is recorded by user_callback() (via begin_frame()/end_frame())
	// and submitted from end_frame(); hold the flip until the GPU has finished it (stall()), so the
	// overlay is on every frame with vsync on or off.
	if ((self->flags & StateDestroying) == 0 && self->user_callback)
	{
		self->apply_scan_result();
		self->user_callback(displayBufferIndex);
		self->stall();
	}

	return self->sceVideoOutSubmitFlip_d.invoke<int>(videoOutHandle, displayBufferIndex, flipMode, flipArg);
}

void* render_context_agc::sceAgcDcbSetFlip_h(void* cb, uint32_t videoOutHandle, int32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg)
{
	render_context_base::hook_guard guard;
	auto* self = instance();
	auto* game_dcb = reinterpret_cast<sce::Agc::DrawCommandBuffer*>(cb);

	// Some titles queue two flips back to back for the same frame (one per video-out handle);
	// the overlay is already in the buffer by then, so only draw on the first.
	const void* write_ptr = game_dcb ? (const uint8_t*)game_dcb->getSubmitPointer() + game_dcb->getSubmitSize() * sizeof(uint32_t) : nullptr;
	const bool back_to_back = write_ptr && write_ptr == self->last_flip_end;

	if (game_dcb && !back_to_back && (self->flags & StateDestroying) == 0 && self->user_callback)
	{
		self->video_out_handle = videoOutHandle;
		self->apply_scan_result();

		// The buffer being flipped is whatever the game rendered to last: scan its DCB (the
		// current segment, up to this flip) for the most recently bound colour target. This
		// works no matter when the module attached, unlike sceVideoOutRegisterBuffers2.
		// Only needed while the scan-out buffers are unknown: once they are, this would just be
		// a scan of the game's whole command buffer on its render thread every frame.
		const bool slot_known = displayBufferIndex >= 0 && displayBufferIndex < (int32_t)kMaxFrameContexts && self->scanout_buffers[displayBufferIndex].captured;
		sce::Agc::CxRenderTarget rt;
		if (!slot_known && pm4_agc::find_last_render_target((const uint32_t*)game_dcb->getSubmitPointer(), game_dcb->getSubmitSize(), rt))
		{
			if (!self->has_captured_render_target)
			{
				sce::Agc::Core::RenderTargetSpec spec;
				if (sce::Agc::Core::translate(&spec, &rt) == SCE_OK)
					LOG_INFO("agc: flip target from game DCB: %ux%u\n", spec.getWidth(), spec.getHeight());
			}

			self->captured_render_target = rt;
			self->has_captured_render_target = true;
		}

		self->inject_mode = true;
		self->dcb_ready = false;
		self->user_callback(displayBufferIndex);
		self->inject_mode = false;

		// Our frame DCB isn't submitted on its own: the game's DCB calls into it, so it runs on
		// the GPU after everything the game rendered this frame and before the flip packet.
		if (self->dcb_ready && self->current_dcb && self->current_dcb->getSubmitSize() > 0)
		{
			game_dcb->jump(sce::Agc::JumpMode::kCall, sce::Agc::CachePolicy::kLru,
				(sce::Agc::PacketAddress)self->current_dcb->getSubmitPointer(), self->current_dcb->getSubmitSize());
		}
		self->dcb_ready = false;
	}

	void* res = self->sceAgcDcbSetFlip_d.invoke<void*>(cb, videoOutHandle, displayBufferIndex, flipMode, flipArg);

	if (game_dcb)
		self->last_flip_end = (const uint8_t*)game_dcb->getSubmitPointer() + game_dcb->getSubmitSize() * sizeof(uint32_t);

	return res;
}
