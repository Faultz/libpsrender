#include "../render_context.h"

// SDK stubs this file calls; linked only when this object is (see libpsutil.h).
#pragma comment(lib, "libSceVideoOut_stub_weak.a")
#include "../wireframe.h"

#include <video_out.h>

int render_context::sceVideoOutSubmitFlip_h(uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg)
{
	render_context_base::hook_guard guard;

	auto* self = instance();

	self->video_out_handle = videoOutHandle;
	if (self->video_out_lazy_init)
		self->lazy_init_non_pm4(videoOutHandle);

	if (self->flags & UnlockFps)
		sceVideoOutSetFlipRate(videoOutHandle, 0);

	if (self->flags & FlipModeVSync)
	{
		flipMode = SCE_VIDEO_OUT_FLIP_MODE_VSYNC;
	}

	// Only the flip path that owns the overlay drives the user callback. A game that
	// also calls one of the sceGnmSubmitAndFlip* entry points would otherwise re-enter
	// ImGui mid-frame; see flip_path in render_context.h.
	if (!self->claim_flip_path(flip_path::video_out))
		return self->sceVideoOutSubmitFlip_d.invoke<int>(videoOutHandle, displayBufferIndex, flipMode, flipArg);

	// The game's rendering for this buffer is already queued (plain submits); our overlay goes on
	// the same graphics queue after it, into the buffer being flipped, and the flip is only
	// forwarded once the overlay has completed. A CPU flip does not wait for the GPU, so without
	// this wait the overlay would be missing or half drawn on screen whenever vsync is off.
	if ((self->flags & StateDestroying) == 0 && self->user_callback)
	{
		self->submit_mode = overlay_submit::own_submit;
		psrender::wireframe::in_overlay = true;
		self->user_callback(displayBufferIndex);
		psrender::wireframe::in_overlay = false;
		self->stall();
	}

	auto res = self->sceVideoOutSubmitFlip_d.invoke<int>(videoOutHandle, displayBufferIndex, flipMode, flipArg);

	if (self->dump_dcb)
	{
		self->dump();
	}

	return res;
}
