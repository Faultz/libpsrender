#include "../render_context_agc.h"
#include "../pm4/pm4_render_target_agc.h"

// AGC counterpart of hooks/sce_gnm.cpp's plain-submit observers. Unlike Gnm, there's no
// separate "flip-integrated" submit call to distinguish from plain ones — every
// sce::Agc::submitGraphics() call is a plain submit, and the flip itself is a wholly
// separate sceVideoOutSubmitFlip call (see the file comment at the top of
// render_context_agc.h) — so there's only one capture point here, not two, and nothing
// keyed to a displayBufferIndex slot.
void render_context_agc::observe_submit(void* const dcbGpuAddrs[], const uint32_t dcbSizesInDwords[], uint32_t count)
{
	sce::Agc::CxRenderTarget target;
	if (!pm4_agc::find_largest_render_target(dcbGpuAddrs, dcbSizesInDwords, count, target))
		return;

	if (!has_captured_render_target)
	{
		sce::Agc::Core::RenderTargetSpec spec;
		if (sce::Agc::Core::translate(&spec, &target) == SCE_OK)
			LOG_INFO("agc: PM4 captured render target %ux%u\n", spec.getWidth(), spec.getHeight());
	}

	captured_render_target     = target;
	has_captured_render_target = true;
}

// sceAgcDriverSubmitCommandBuffer(driverHandle, info) — the one real low-level submit
// point both sce::Agc::submitGraphics() overloads funnel through (see the comment on
// submit_command_buffer_info in render_context_agc.h). Observer only: never alters the
// submit itself, and driverHandle/info are forwarded to the real implementation
// untouched.
int64_t render_context_agc::sceAgcDriverSubmitCommandBuffer_h(int64_t driverHandle, submit_command_buffer_info* info)
{
	render_context_base::hook_guard guard;
	auto* self = instance();

	// The PM4 capture is a fallback for when the scan-out buffers are unknown. Once they are
	// (sceVideoOutRegisterBuffers2 or renderer::set_scanout_buffers), stop scanning every one
	// of the game's submits on its own submit thread.
	if ((self->flags & UsePm4RenderTarget) && (self->flags & StateDestroying) == 0 && !self->scanout_buffers[0].captured &&
		info && info->dcbGpuAddr && info->dcbSizeInDwords > 0)
	{
		void* addr = const_cast<void*>(info->dcbGpuAddr);
		self->observe_submit(&addr, &info->dcbSizeInDwords, 1);
	}

	return self->sceAgcDriverSubmitCommandBuffer_d.invoke<int64_t>(driverHandle, info);
}
