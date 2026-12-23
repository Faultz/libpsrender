#include "../render_context.h"

// SDK stubs this file calls; linked only when this object is (see libpsutil.h).
#pragma comment(lib, "libSceVideoOut_stub_weak.a")
#include "../gnm/gnm_dispatch.h"
#include "../wireframe.h"

#include <video_out.h>

int render_context::sceVideoOutSubmitFlip_h(uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg)
{
	render_context_base::hook_guard guard;

	auto* self = instance();

	if (self->compositor)
		return self->compositor_flip(videoOutHandle, displayBufferIndex, flipMode, flipArg);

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

// GnmCompositor's present (see render_context.h). Its frame loop is: composite into a display
// buffer, sceGnmSubmitCommandBuffers, wait for that submit's EOP, sceVideoOutSubmitFlip of that
// buffer. The composite submit was seen by the sceGnmSubmitCommandBuffers observer and left the
// buffer it drew into as the pending target; the overlay is drawn into it on the same queue,
// waited for, and only then is the flip forwarded.
int render_context::compositor_flip(uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg)
{
	video_out_handle = videoOutHandle;

	auto forward = [&]() { return sceVideoOutSubmitFlip_d.invoke<int>(videoOutHandle, displayBufferIndex, flipMode, flipArg); };

	ccount.flips.fetch_add(1);
	ccount.last_index.store(displayBufferIndex);

	// What is on screen after this flip (own flips re-flip it; see proxy_flip).
	last_real_index = static_cast<int32_t>(displayBufferIndex) >= 0 ? displayBufferIndex : UINT32_MAX;

	// Index -1 is the compositor's blank flip (its fallback when a flip is refused).
	if (static_cast<int32_t>(displayBufferIndex) < 0 || !claim_flip_path(flip_path::video_out) || (flags & StateDestroying) || !user_callback)
	{
		ccount.blank.fetch_add(1);
		has_pending_render_target = false;
		return forward();
	}

	// Nothing submitted since the last flip: the compositor is showing an already-flipped buffer
	// again (it does when only a zoom/cursor/layout change is pending). That buffer has the
	// overlay in it already; drawing it again would blend the translucent parts twice. Both of the
	// compositor's submit calls count (sceGnmSubmitCommandBuffers and ...WithPid).
	if (submits_since_flip.exchange(0) == 0)
	{
		ccount.no_submit.fetch_add(1);
		has_pending_render_target = false;
		return forward();
	}

	// The buffer's target: this frame's capture if the PM4 scan found one, otherwise the one this
	// buffer had last time (its address, format and size do not change while the output mode
	// stays the same; a mode change registers new buffers at other indices).
	sce::Gnm::RenderTarget target;
	if (has_pending_render_target)
	{
		target = pending_render_target;
		has_pending_render_target = false;
		if (displayBufferIndex < kMaxDisplayIndex)
		{
			display_targets[displayBufferIndex]      = target;
			display_target_known[displayBufferIndex] = true;
		}
	}
	else if (displayBufferIndex < kMaxDisplayIndex && display_target_known[displayBufferIndex])
	{
		target = display_targets[displayBufferIndex];
		ccount.cached.fetch_add(1);
	}
	else
	{
		ccount.no_target.fetch_add(1);
		return forward();
	}

	// When video out's own record of the buffer can be read, it must be what the composite drew
	// into; otherwise the last draw went to some intermediate surface, and drawing there would
	// damage the compositor's next frame rather than show anything.
	if (void* registered = registered_display_buffer(videoOutHandle, displayBufferIndex))
	{
		if (registered != target.getBaseAddress())
		{
			ccount.mismatch.fetch_add(1);
			if (displayBufferIndex < kMaxDisplayIndex)
				display_target_known[displayBufferIndex] = false;   // do not reuse it either
			static uint32_t mismatches = 0;
			if (mismatches++ % 300 == 0)
				LOG_WARNING("compositor: flip of buffer %u (0x%p) but its composite last drew into 0x%p; no overlay this frame (%u so far)\n",
					displayBufferIndex, registered, target.getBaseAddress(), mismatches);
			return forward();
		}
	}

	ccount.drawn.fetch_add(1);

	// The overlay is complete on the GPU before the flip goes out (stall below), so any slot is
	// free again by the next frame; rotating just keeps ImGui's per-slot vertex buffers apart.
	const uint32_t slot = compositor_frames++ % static_cast<uint32_t>(target_count);
	render_targets[slot]       = target;
	captured_render_target     = target;
	has_captured_render_target = true;

	const auto fmt = target.getDataFormat();
	target_is_srgb = fmt.m_asInt == sce::Gnm::kDataFormatR8G8B8A8UnormSrgb.m_asInt || fmt.m_asInt == sce::Gnm::kDataFormatB8G8R8A8UnormSrgb.m_asInt;

	static bool reported = false;
	if (!reported)
	{
		reported = true;
		LOG_INFO("compositor: overlay bound, display buffer %u -> %ux%u fmt 0x%08X @ 0x%p\n", displayBufferIndex,
			target.getWidth(), target.getHeight(), fmt.m_asInt, target.getBaseAddress());
	}

	gnm_dispatch::refresh_mode();

	submit_mode        = overlay_submit::own_submit;
	overlay_submitting = true;
	psrender::wireframe::in_overlay = true;
	user_callback(static_cast<int>(slot));
	psrender::wireframe::in_overlay = false;
	overlay_submitting = false;
	stall();

	const int res = forward();

	if (dump_dcb)
		dump();

	return res;
}

// Called at sceGnmSysSubmitFlipHandleProxy, i.e. in a compositor frame with no flip of its own (on
// the compositor's thread, where its flips happen too, so the two never overlap). See the
// comment on proxy_flip_enabled in render_context.h.
void render_context::proxy_flip()
{
	if (!proxy_flip_enabled || !compositor || (flags & StateDestroying) || !user_callback || current_flip_path() != flip_path::video_out)
		return;

	// This frame's composite: the display buffer the compositor's submit drew into.
	if (!has_pending_render_target)
	{
		ccount.own_flip_no_frame.fetch_add(1);
		return;
	}
	const sce::Gnm::RenderTarget fresh = pending_render_target;
	uint32_t src = UINT32_MAX;
	for (uint32_t i = 0; i < kMaxDisplayIndex; i++)
	{
		if (display_target_known[i] && display_targets[i].getBaseAddress() == fresh.getBaseAddress())
		{
			src = i;
			break;
		}
	}
	if (src == UINT32_MAX)
	{
		ccount.own_flip_no_frame.fetch_add(1);
		return;
	}

	// One of our own two buffers, the one not on screen (they alternate).
	if (!ensure_own_buffers(display_targets[src]))
	{
		ccount.own_flip_no_buffer.fetch_add(1);
		return;
	}
	const uint32_t which = own_next;
	const uint32_t dst = static_cast<uint32_t>(own_first_index) + which;
	const sce::Gnm::RenderTarget target = own_targets[which];
	const size_t bytes = static_cast<size_t>(display_targets[src].getSliceSizeInBytes());

	// The buffer we are about to draw into stays on screen until our previous flip (of the other one)
	// has happened; drawing before that would show it half-done.
	const uint64_t wait_start = sceKernelGetProcessTime();
	while (sceVideoOutIsFlipPending(video_out_handle) > 0 && sceKernelGetProcessTime() - wait_start < 20000)
		sceKernelUsleep(200);

	const uint32_t slot = compositor_frames++ % static_cast<uint32_t>(target_count);
	render_targets[slot]       = target;
	captured_render_target     = target;
	has_captured_render_target = true;

	gnm_dispatch::refresh_mode();

	// The corrected copy draws the compositor's frame through an sRGB view of it (see
	// own_copy_linearize); otherwise, or for a format without an sRGB twin, the raw byte copy.
	const uint32_t src_fmt = display_targets[src].getDataFormat().m_asInt;
	sce::Gnm::DataFormat srgb_fmt = sce::Gnm::kDataFormatInvalid;
	if (src_fmt == sce::Gnm::kDataFormatB8G8R8A8Unorm.m_asInt)
		srgb_fmt = sce::Gnm::kDataFormatB8G8R8A8UnormSrgb;
	else if (src_fmt == sce::Gnm::kDataFormatR8G8B8A8Unorm.m_asInt)
		srgb_fmt = sce::Gnm::kDataFormatR8G8B8A8UnormSrgb;

	if (own_copy_linearize && srgb_fmt.m_asInt != sce::Gnm::kDataFormatInvalid.m_asInt)
	{
		blit_texture.initFromRenderTarget(&display_targets[src], false);
		blit_texture.setDataFormat(srgb_fmt);
		blit_texture.setResourceMemoryType(sce::Gnm::kResourceMemoryTypeRO);
		pre_flush    = true;
		blit_pending = true;
	}
	else
	{
		pre_copy = { target.getBaseAddress(), display_targets[src].getBaseAddress(), bytes };
	}
	own_submit_ok = false;

	submit_mode        = overlay_submit::own_submit;
	overlay_submitting = true;
	psrender::wireframe::in_overlay = true;
	user_callback(static_cast<int>(slot));
	psrender::wireframe::in_overlay = false;
	overlay_submitting = false;
	pre_copy     = {};
	pre_flush    = false;
	blit_pending = false;
	stall();

	// Without our frame on the GPU the buffer still holds what it showed: no flip needed.
	if (!own_submit_ok)
	{
		ccount.own_flip_no_draw.fetch_add(1);
		return;
	}

	const int res = sceVideoOutSubmitFlip_d.invoke<int>(video_out_handle, dst, SCE_VIDEO_OUT_FLIP_MODE_VSYNC, 0);
	if (res == SCE_OK)
	{
		own_next = which ^ 1u;
		ccount.own_flips.fetch_add(1);
	}
	else
	{
		ccount.own_flip_failed.fetch_add(1);
		ccount.own_flip_last_error.store(res);
	}
}

// Two display buffers like the compositor's (same size, format, tiling), registered with video out
// at the highest free pair of indices. Once; a different size later (output mode change) turns own
// flips off for this run rather than re-registering under the compositor.
bool render_context::ensure_own_buffers(const sce::Gnm::RenderTarget& like)
{
	if (own_group >= 0)
		return own_targets[0].getWidth() == like.getWidth() && own_targets[0].getHeight() == like.getHeight() &&
			own_targets[0].getSliceSizeInBytes() == like.getSliceSizeInBytes() &&
			own_targets[0].getDataFormat().m_asInt == like.getDataFormat().m_asInt &&
			own_targets[0].getTileMode() == like.getTileMode();
	if (own_failed)
		return false;

	auto fail = [&](const char* why, int code) {
		LOG_ERROR("compositor: own flips off: %s (0x%08X)\n", why, code);
		snprintf(own_status, sizeof(own_status), "off: %s (0x%08X)", why, code);
		own_failed = true;
		release_own_buffers();
		return false;
	};

	// Video out names the layout only; the compositor's buffer is B8G8R8A8 (fmt 0x00F2E00A on HW).
	const uint32_t fmt = like.getDataFormat().m_asInt;
	uint32_t vo_format = 0;
	if (fmt == sce::Gnm::kDataFormatB8G8R8A8Unorm.m_asInt || fmt == sce::Gnm::kDataFormatB8G8R8A8UnormSrgb.m_asInt)
		vo_format = SCE_VIDEO_OUT_PIXEL_FORMAT_B8_G8_R8_A8_SRGB;
	else if (fmt == sce::Gnm::kDataFormatR8G8B8A8Unorm.m_asInt || fmt == sce::Gnm::kDataFormatR8G8B8A8UnormSrgb.m_asInt)
		vo_format = SCE_VIDEO_OUT_PIXEL_FORMAT_R8_G8_B8_A8_SRGB;
	else if (fmt == sce::Gnm::kDataFormatB10G10R10A2Unorm.m_asInt)
		vo_format = SCE_VIDEO_OUT_PIXEL_FORMAT_B10_G10_R10_A2;
	else
		return fail("the compositor's buffer format has no video out equivalent", static_cast<int>(fmt));

	// Our buffers are 64 KB-aligned: video out refuses others (MEMORY_INVALID_ALIGNMENT 0x80290015 for
	// buffers at the compositor's own +0x8000 offset). The compositor's buffers being only 32 KB-aligned
	// means the tiled layout does not depend on address bits above that, so the raw copy holds.
	constexpr size_t k_period = 2u << 20;
	own_offset = 0;
	const size_t align = 64u << 10;
	const size_t one   = (static_cast<size_t>(like.getSliceSizeInBytes()) + align - 1) & ~(align - 1);
	const size_t slot  = (one + own_offset + k_period - 1) & ~(k_period - 1);   // one buffer, placed at own_offset
	// Headroom for the pool's own bookkeeping (exactly 2 x 8 MB in a 16 MB pool failed on HW).
	const size_t total = 2 * (slot + k_period) + k_period;

	(void)total;

	// Each buffer is its own direct memory allocation, 2 MB-aligned physically and virtually: with the
	// compositor's tiling mode 3, video out refused 64 KB-physically-aligned pool memory
	// (MEMORY_INVALID_ALIGNMENT), while the public TILE mode had accepted it.
	void* mem[2] = {};
	for (int i = 0; i < 2; i++)
	{
		off_t phys = 0;
		int r = sceKernelAllocateDirectMemory(0, SCE_KERNEL_MAIN_DMEM_SIZE + 500_MB, slot, k_period, SCE_KERNEL_WC_GARLIC, &phys);
		if (r < 0)
			return fail("no direct memory for a display buffer", r);
		own_phys[i] = phys;
		own_size    = slot;
		void* va = nullptr;
		r = sceKernelMapNamedDirectMemory(&va, slot, SCE_KERNEL_PROT_CPU_RW | SCE_KERNEL_PROT_GPU_RW, 0, phys, k_period, "compositor own display buffer");
		if (r < 0)
			return fail("could not map a display buffer", r);
		own_va[i] = va;
		mem[i] = va;
		own_targets[i] = like;
		own_targets[i].setBaseAddress(mem[i]);
	}

	// Exactly what GnmCompositor registers its own display buffers with (sub_A1C0, dce_interface.cpp
	// RegisterBuffer): pixel format 0x80000000, tiling mode 3 (not one of the SDK's public values;
	// the public TILE mode scrambled the picture on HW), aspect 0, pitch = width.
	(void)vo_format;
	SceVideoOutBufferAttribute attr;
	sceVideoOutSetBufferAttribute(&attr, 0x80000000u, 3, 0, like.getWidth(), like.getHeight(), like.getWidth());

	int last_error = 0;
	for (int first = 14; first >= 4; first -= 2)
	{
		const int group = sceVideoOutRegisterBuffers(video_out_handle, first, mem, 2, &attr);
		if (group >= 0)
		{
			own_group       = group;
			own_first_index = first;
			break;
		}
		last_error = group;
	}
	if (own_group < 0)
		return fail("video out refused our display buffers", last_error);

	own_next = 0;
	snprintf(own_status, sizeof(own_status), "buffers %d-%d, %ux%u fmt 0x%08X, phys 0x%llx/0x%llx", own_first_index, own_first_index + 1,
		like.getWidth(), like.getHeight(), fmt, (unsigned long long)own_phys[0], (unsigned long long)own_phys[1]);
	LOG_INFO("compositor: own flip buffers %d-%d (group %d), %ux%u fmt 0x%08X, %zu KB each\n", own_first_index, own_first_index + 1,
		own_group, like.getWidth(), like.getHeight(), fmt, one >> 10);
	return true;
}

// Before the memory goes: put the compositor's own last frame back on screen and let that flip
// happen, then unregister ours. Called from release() with the hooks drained, trampolines still up.
void render_context::release_own_buffers()
{
	if (own_group >= 0)
	{
		if (last_real_index < kMaxDisplayIndex)
			sceVideoOutSubmitFlip_d.invoke<int>(video_out_handle, last_real_index, SCE_VIDEO_OUT_FLIP_MODE_VSYNC, 0);

		const uint64_t start = sceKernelGetProcessTime();
		while (sceVideoOutIsFlipPending(video_out_handle) > 0 && sceKernelGetProcessTime() - start < 200000)
			sceKernelUsleep(1000);
		sceKernelUsleep(20000);   // one more vblank: the flip has been scanned out

		sceVideoOutUnregisterBuffers(video_out_handle, own_group);
		own_group = -1;
		own_first_index = -1;
	}
	for (int i = 0; i < 2; i++)
	{
		if (own_va[i])
		{
			sceKernelMunmap(own_va[i], own_size);
			own_va[i] = nullptr;
		}
		if (own_phys[i] >= 0)
		{
			sceKernelReleaseDirectMemory(own_phys[i], own_size);
			own_phys[i] = -1;
		}
	}
}
