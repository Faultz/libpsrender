#include "../render_context.h"

// SDK stubs this file calls; linked only when this object is (see libpsutil.h).
#pragma comment(lib, "libSceVideoOut_stub_weak.a")
#include "../pm4/pm4_render_target.h"
#include "../wireframe.h"

#include <video_out.h>
#include <algorithm>

bool render_context::all_render_target_slots_captured()
{
	for (int i = 0; i < target_count && i < static_cast<int>(kMaxFrameContexts); i++)
	{
		if (!render_target_slot_captured[i])
			return false;
	}

	return true;
}

void render_context::observe_submit(void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, uint32_t count)
{
	pm4::scan_result result;
	if (!pm4::find_render_targets(dcbGpuAddrs, dcbSizesInBytes, count, result))
		return;

	// Slot 0 at the submit's last draw is the closest thing to "what the game was
	// drawing into most recently"; fall back to the largest target if this submit never
	// drew through slot 0.
	pending_render_target = result.has_last ? result.last : result.largest;
	has_pending_render_target = true;
}

void render_context::request_depth_scan(uint32_t frames)
{
	std::lock_guard<std::mutex> hold(depth_lock);
	depth_accum = pm4::depth_list{};
	depth_scan_frames.store(frames ? frames : 1);
}

void render_context::observe_depth(void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, uint32_t count)
{
	// Submits come from more than one thread; the scan itself is the slow part, so it runs
	// into a local list and only the merge is locked.
	pm4::depth_list found;
	{
		std::lock_guard<std::mutex> hold(depth_lock);
		memcpy(found.carry, depth_accum.carry, sizeof(found.carry));
		found.carry_written = depth_accum.carry_written;
	}

	pm4::find_depth_targets(dcbGpuAddrs, dcbSizesInBytes, count, found);

	std::lock_guard<std::mutex> hold(depth_lock);
	memcpy(depth_accum.carry, found.carry, sizeof(found.carry));
	depth_accum.carry_written = found.carry_written;
	for (uint32_t i = 0; i < found.count; i++)
	{
		const pm4::depth_target& t = found.items[i];

		bool merged = false;
		for (uint32_t j = 0; j < depth_accum.count; j++)
		{
			if (depth_accum.items[j].address == t.address)
			{
				pm4::depth_target& into = depth_accum.items[j];
				into.draws += t.draws;
				for (const pm4::depth_target::viewport& v : t.viewports)
					into.add_viewport(v);
				merged = true;
				break;
			}
		}

		if (!merged && depth_accum.count < pm4::depth_list::kMax)
			depth_accum.items[depth_accum.count++] = t;
	}
	depth_accum.rejected += found.rejected;
	depth_accum.draws += found.draws;
	depth_accum.db_writes += found.db_writes;
	depth_accum.incomplete += found.incomplete;
	depth_accum.depth_draws += found.depth_draws;
	depth_accum.seen_mask |= found.seen_mask;
}

void render_context::depth_frame_done()
{
	std::lock_guard<std::mutex> hold(depth_lock);

	const uint32_t left = depth_scan_frames.load();
	if (left == 0)
		return;

	if (left > 1)
	{
		depth_scan_frames.store(left - 1);
		return;
	}

	// Most-used first: the scene's depth buffer is drawn into far more than shadow maps or
	// the UI's.
	std::sort(depth_accum.items, depth_accum.items + depth_accum.count,
		[](const pm4::depth_target& a, const pm4::depth_target& b) { return a.draws > b.draws; });

	depth_result = depth_accum;
	depth_scan_frames.store(0);
	depth_serial.fetch_add(1);

	LOG_INFO("pm4: depth scan found %u depth buffer(s): %u draws scanned, %u depth register writes, %u draws before the depth registers were all seen (z_info/z_read_base/depth_size seen: %s), %u draws with depth on, %u rejected\n",
		depth_result.count, depth_result.draws, depth_result.db_writes, depth_result.incomplete, (depth_result.seen_mask & 0x45) == 0x45 ? "all" : "not all", depth_result.depth_draws, depth_result.rejected);
	for (uint32_t i = 0; i < depth_result.count; i++)
	{
		const pm4::depth_target& t = depth_result.items[i];
		const pm4::depth_target::viewport vp = t.main_viewport();
		LOG_INFO("pm4:   0x%llx %ux%u fmt %u tile %u htile %d%s, %u draws, viewport %.0f,%.0f %.0fx%.0f (%u draws)\n", (unsigned long long)t.address, t.pitch, t.height,
			t.format, t.tile_mode, t.htile ? 1 : 0, t.htile_tc ? " (tc)" : "", t.draws, vp.x, vp.y, vp.w, vp.h, vp.draws);
	}
}

uint32_t render_context::get_depth_targets(pm4::depth_target* out, uint32_t max)
{
	std::lock_guard<std::mutex> hold(depth_lock);
	const uint32_t n = depth_result.count < max ? depth_result.count : max;
	for (uint32_t i = 0; i < n; i++)
		out[i] = depth_result.items[i];
	return n;
}

void render_context::capture_flip_render_target(void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, uint32_t count, uint32_t displayBufferIndex)
{
	if (displayBufferIndex >= kMaxFrameContexts || render_target_slot_captured[displayBufferIndex])
		return;

	sce::Gnm::RenderTarget target;
	bool                   have_target = false;

	// The flip command buffer carries the frame's last pass in some games and nothing
	// but the flip itself in others; when it comes up empty, use whatever the plain
	// submits leading up to this flip turned up.
	pm4::scan_result result;
	if (pm4::find_render_targets(dcbGpuAddrs, dcbSizesInBytes, count, result))
	{
		target = result.has_last ? result.last : result.largest;
		have_target = true;
	}
	else if (has_pending_render_target)
	{
		target = pending_render_target;
		have_target = true;
	}

	if (!have_target)
		return;

	captured_render_target = target;
	has_captured_render_target = true;

	auto fmt = target.getDataFormat();
	target_is_srgb = (fmt.getTextureChannelType() == sce::Gnm::kTextureChannelTypeSrgb ||
		fmt.m_asInt == sce::Gnm::kDataFormatR8G8B8A8UnormSrgb.m_asInt ||
		fmt.m_asInt == sce::Gnm::kDataFormatB8G8R8A8UnormSrgb.m_asInt);

	render_targets[displayBufferIndex] = target;
	render_target_slot_captured[displayBufferIndex] = true;

	// Each display buffer index should end up with a distinct base address; if two
	// slots report the same one, the target being picked isn't the buffer being flipped.
	LOG_INFO("pm4: display buffer %u -> %ux%u @ 0x%p\n", displayBufferIndex, target.getWidth(), target.getHeight(), target.getBaseAddress());

	// Consumed - the next flip wants a capture from the frame that follows this one.
	has_pending_render_target = false;
}

// An inserted frame (request_inserted_flip): the game's work and our overlay, ending in the
// game's own flip packet, are submitted flipping OUR display buffer; then a command buffer
// holding nothing but a flip packet flips the game's buffer. Both flips are vsynced, so the
// inserted frame is on screen for one vblank and the game's for the next. The first flip
// carries the game's previous flipArg: a game that reads the flip status to find out which
// of its buffers is shown still sees the one before.
template <typename SubmitFlip>
int render_context::submit_with_insert(SubmitFlip submit, uint32_t count, void* dcbs[], uint32_t* sizes, void* ccbs[], uint32_t* ccb_sizes,
	uint32_t display_index, int64_t flip_arg, bool& done)
{
	done = false;

	if (!flip_dcb_memory)
	{
		flip_dcb_memory = static_cast<uint32_t*>(onion_memory_allocator->allocate(kFlipDcbs * kFlipDcbDwords * 4, 256, "inserted flip dcbs"));
		flip_dcb_labels = static_cast<volatile uint64_t*>(onion_memory_allocator->allocate(kFlipDcbs * sizeof(uint64_t), 8, "inserted flip labels"));
		if (!flip_dcb_memory || !flip_dcb_labels)
		{
			insert_broken = true;
			inserted_why = "no memory for the flip command buffers";
			return SCE_OK;
		}
		for (uint32_t i = 0; i < kFlipDcbs; i++)
			flip_dcb_labels[i] = 0;
	}

	const uint32_t slot = flip_dcb_next;
	if (flip_dcb_labels[slot] != 0)
	{
		inserted_why = "the flip queue is full";
		return SCE_OK;
	}

	const int first = submit(count, dcbs, sizes, ccbs, ccb_sizes, insert_index, (uint32_t)SCE_VIDEO_OUT_FLIP_MODE_VSYNC,
		have_last_flip_arg ? last_flip_arg : flip_arg);
	if (first != SCE_OK)
	{
		inserted_why = "VideoOut refused the inserted frame's flip";
		return first;
	}
	done = true;

	uint32_t* const mem = flip_dcb_memory + slot * kFlipDcbDwords;
	sce::Gnm::DrawCommandBuffer cb;
	cb.init(mem, kFlipDcbDwords * 4, nullptr, nullptr);
	flip_dcb_labels[slot] = 1;
	cb.prepareFlip((void*)&flip_dcb_labels[slot], 0);

	void*    flip_dcb  = cb.m_beginptr;
	uint32_t flip_size = static_cast<uint32_t>((uintptr_t)cb.m_cmdptr - (uintptr_t)cb.m_beginptr);
	flip_dcb_next = (slot + 1) % kFlipDcbs;

	const int second = submit(1, &flip_dcb, &flip_size, nullptr, nullptr, display_index, (uint32_t)SCE_VIDEO_OUT_FLIP_MODE_VSYNC, flip_arg);
	if (second != SCE_OK)
	{
		// The game's frame was drawn but never shown. Stop inserting for good: losing its
		// frames is worse than having no inserted ones.
		flip_dcb_labels[slot] = 0;
		insert_broken = true;
		inserted_why = "VideoOut refused the game's flip after an inserted frame; frame generation is off";
		LOG_ERROR("inserted frame: the game's flip of buffer %u failed (0x%08X); no more inserted frames\n", display_index, second);
		return SCE_OK;
	}

	inserted_count++;
	inserted_why = nullptr;
	return SCE_OK;
}

// Plain submits carry the game's actual rendering. These hooks observe only: they never
// drive the overlay and never touch the submit itself.
//
// The *_h functions below are the static minhook thunks: they run outside any instance
// context, so each reaches the live backend through instance() (set in create()). The
// thunks are only ever installed between create() and release(), and release() removes the
// hooks before clearing the instance, so instance() is non-null whenever one fires.
int render_context::sceGnmSubmitCommandBuffers_h(uint32_t count, void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, void* ccbGpuAddrs[], uint32_t* ccbSizesInBytes)
{
	render_context_base::hook_guard guard;

	auto* self = instance();

	// The compositor's target is taken afresh for every flip (see compositor_flip), so its
	// submits are always scanned; our own overlay submit, made from inside the flip hook, never.
	const bool want_target = self->compositor ? !self->overlay_submitting : !self->all_render_target_slots_captured();
	if (self->compositor && !self->overlay_submitting)
	{
		self->submits_since_flip.fetch_add(1);
		self->ccount.submits.fetch_add(1);
		self->ccount.plain_submits.fetch_add(1);
	}
	if ((self->flags & UsePm4RenderTarget) && (self->flags & StateDestroying) == 0 && want_target)
		self->observe_submit(dcbGpuAddrs, dcbSizesInBytes, count);

	if (self->depth_scan_running() && (self->flags & StateDestroying) == 0)
		self->observe_depth(dcbGpuAddrs, dcbSizesInBytes, count);

	return self->sceGnmSubmitCommandBuffers_d.invoke<int>(count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes);
}

int render_context::sceGnmSysSubmitCommandBuffersWithPid_h(uint32_t pid, uint32_t count, void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, void* ccbGpuAddrs[], uint32_t* ccbSizesInBytes)
{
	render_context_base::hook_guard guard;

	auto* self = instance();
	if (self->compositor && !self->overlay_submitting)
	{
		self->submits_since_flip.fetch_add(1);
		self->ccount.submits.fetch_add(1);
		self->ccount.pid_submits.fetch_add(1);
	}

	return self->sceGnmSysSubmitCommandBuffersWithPid_d.invoke<int>(pid, count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes);
}

uint64_t render_context::sceGnmSysSubmitFlipHandleProxy_h(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
	render_context_base::hook_guard guard;

	auto* self = instance();
	const uint64_t now = sceKernelGetProcessTime();
	const uint64_t prev = self->ccount.proxy_last_us.exchange(now);
	if (prev)
		self->ccount.proxy_gap_us.store(static_cast<uint32_t>(now - prev));
	self->ccount.proxy_calls.fetch_add(1);

	// Observation only: what this frame's composite drew into. The pending target is left for
	// compositor_flip, which consumes it on the next real flip.
	if (self->compositor && (self->flags & StateDestroying) == 0)
	{
		if (self->has_pending_render_target)
		{
			void* const base = self->pending_render_target.getBaseAddress();
			self->ccount.proxy_target_base.store(reinterpret_cast<uint64_t>(base));

			bool known = false;
			for (uint32_t i = 0; i < kMaxDisplayIndex; i++)
			{
				if (self->display_target_known[i] && self->display_targets[i].getBaseAddress() == base)
				{
					self->ccount.proxy_target_known.fetch_add(1);
					self->ccount.proxy_target_index.store(i);
					known = true;
					break;
				}
			}
			if (!known)
				self->ccount.proxy_target_other.fetch_add(1);
		}
		else
		{
			self->ccount.proxy_no_target.fetch_add(1);
		}
	}

	const uint64_t res = self->sceGnmSysSubmitFlipHandleProxy_d.invoke<uint64_t>(a, b, c, d, e, f);
	self->ccount.proxy_ret.store(res);

	// This frame's composite target (if any) belongs to the compositor's next real flip, not to us.
	if (self->compositor)
		self->proxy_flip();
	return res;
}

int render_context::sceGnmSubmitCommandBuffersForWorkload_h(uint64_t workload, uint32_t count, void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, void* ccbGpuAddrs[], uint32_t* ccbSizesInBytes)
{
	render_context_base::hook_guard guard;

	auto* self = instance();

	if ((self->flags & UsePm4RenderTarget) && (self->flags & StateDestroying) == 0 && !self->all_render_target_slots_captured())
		self->observe_submit(dcbGpuAddrs, dcbSizesInBytes, count);

	if (self->depth_scan_running() && (self->flags & StateDestroying) == 0)
		self->observe_depth(dcbGpuAddrs, dcbSizesInBytes, count);

	return self->sceGnmSubmitCommandBuffersForWorkload_d.invoke<int>(workload, count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes);
}

int render_context::sceGnmSubmitAndFlipCommandBuffers_h(uint32_t count, void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, void* ccbGpuAddrs[], uint32_t* ccbSizesInBytes, uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg)
{
	render_context_base::hook_guard guard;

	psrender::wireframe::reset_frame();

	auto* self = instance();

	self->video_out_handle = videoOutHandle;
	if (self->video_out_lazy_init)
		self->lazy_init_non_pm4(videoOutHandle);

	if (self->flags & UsePm4RenderTarget)
	{
		// Capture the game's own render target straight from its PM4 stream, before we
		// might append our overlay DCB below — but only once per displayBufferIndex
		// slot. The buffer/format/size for a given slot don't change frame to frame, so
		// there's no reason to keep walking the DCB for it once we already have it.
		self->capture_flip_render_target(dcbGpuAddrs, dcbSizesInBytes, count, displayBufferIndex);
		self->verify_slot_target(videoOutHandle, displayBufferIndex);
	}

	if (self->depth_scan_running() && (self->flags & StateDestroying) == 0)
	{
		self->observe_depth(dcbGpuAddrs, dcbSizesInBytes, count);
		self->depth_frame_done();
	}

	if (self->flags & UnlockFps)
		sceVideoOutSetFlipRate(self->video_out_handle, 0);

	if (self->flags & FlipModeVSync)
		flipMode = SCE_VIDEO_OUT_FLIP_MODE_VSYNC;

	// Only the flip path that owns the overlay drives the user callback. A game that
	// also calls one of the other two flip entry points would otherwise re-enter ImGui
	// mid-frame; see flip_path in render_context.h.
	if (!self->claim_flip_path(flip_path::gnm) || (self->flags & StateDestroying) || !self->user_callback)
		return self->sceGnmSubmitAndFlipCommandBuffer_d.invoke<int>(count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes, videoOutHandle, displayBufferIndex, flipMode, flipArg);

	// Record the overlay into this slot's DCB, then submit it inside the game's own call: the
	// game's work, our overlay, the game's flip packet. The GPU only flips after the overlay is
	// drawn, so it is on every frame with vsync on or off, and nothing waits on the CPU.
	self->submit_mode = overlay_submit::splice;
	self->dcb_frame_ready = false;
	psrender::wireframe::in_overlay = true;
	self->user_callback(displayBufferIndex);
	psrender::wireframe::in_overlay = false;

	void* new_dcbs[kMaxSubmitDcbs] = {};
	uint32_t new_dcb_sizes[kMaxSubmitDcbs] = {};
	void* new_ccbs[kMaxSubmitDcbs] = {};
	uint32_t new_ccb_sizes[kMaxSubmitDcbs] = {};
	uint32_t new_count = 0;

	int res;
	bool spliced = self->dcb_frame_ready && self->splice_overlay(count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes, new_dcbs, new_dcb_sizes, new_ccbs, new_ccb_sizes, new_count);
	if (spliced)
	{
		bool inserted = false;
		if (self->insert_requested && !self->insert_broken)
		{
			res = self->submit_with_insert([&](uint32_t n, void** d, uint32_t* s, void** c, uint32_t* cs, uint32_t index, uint32_t mode, int64_t arg)
				{ return self->sceGnmSubmitAndFlipCommandBuffer_d.invoke<int>(n, d, s, c, cs, videoOutHandle, index, mode, arg); },
				new_count, new_dcbs, new_dcb_sizes, ccbGpuAddrs ? new_ccbs : nullptr, ccbSizesInBytes ? new_ccb_sizes : nullptr,
				displayBufferIndex, flipArg, inserted);
		}
		if (!inserted)
			res = self->sceGnmSubmitAndFlipCommandBuffer_d.invoke<int>(new_count, new_dcbs, new_dcb_sizes, ccbGpuAddrs ? new_ccbs : nullptr, ccbSizesInBytes ? new_ccb_sizes : nullptr,
				videoOutHandle, displayBufferIndex, flipMode, flipArg);

		if (res != SCE_OK)
		{
			self->on_splice_rejected(res);
			spliced = false;
		}
	}
	if (!spliced)
	{
		res = self->sceGnmSubmitAndFlipCommandBuffer_d.invoke<int>(count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes, videoOutHandle, displayBufferIndex, SCE_VIDEO_OUT_FLIP_MODE_VSYNC, flipArg);

		if (res == SCE_OK && self->dcb_frame_ready && self->current_lw_context && self->curr_frame_context)
		{
			auto& cb = self->current_lw_context->m_dcb;
			const uint32_t cur_dwords = static_cast<uint32_t>(cb.m_cmdptr - cb.m_beginptr);
			uint32_t pad_dwords = (8u - (cur_dwords & 7u)) & 7u;
			if (pad_dwords == 1)
				pad_dwords += 8;

			if (pad_dwords >= 2 && cb.reserveSpaceInDwords(pad_dwords))
			{
				const uint32_t nop_count = pad_dwords - 2;
				*cb.m_cmdptr++ = 0xC0001000u | (nop_count << 16);
				for (uint32_t i = 0; i < nop_count + 1; i++)
					*cb.m_cmdptr++ = 0;
			}

			void* our_dcb = cb.m_beginptr;
			uint32_t our_size = static_cast<uint32_t>((uintptr_t)cb.m_cmdptr - (uintptr_t)cb.m_beginptr);
			if (our_dcb && our_size > 0 && (our_size & 0x1F) == 0)
			{
				sce::Gnm::flushGarlic();
				*self->curr_frame_context->context_label = label_active;
				int sub_res = SCE_OK;
				if (self->sceGnmSubmitCommandBuffers_d.is_created())
					sub_res = self->sceGnmSubmitCommandBuffers_d.invoke<int>(1, &our_dcb, &our_size, nullptr, nullptr);
				else
					sub_res = self->current_lw_context->submit();

				if (sub_res != SCE_OK)
				{
					static bool logged_sub_err = false;
					if (!logged_sub_err)
					{
						logged_sub_err = true;
						LOG_ERROR("overlay SubmitCommandBuffers failed: 0x%08X (size=%u)\n", sub_res, our_size);
					}
					*self->curr_frame_context->context_label = label_free;
				}
			}
		}
	}
	self->dcb_frame_ready = false;
	self->last_flip_arg = flipArg;
	self->have_last_flip_arg = true;

	if (self->dump_dcb)
		self->dump();

	return res;
}

int render_context::sceGnmSubmitAndFlipCommandBuffersForWorkload_h(int workloadId, uint32_t count, void* dcbGpuAddrs[], uint32_t* dcbSizesInBytes, void* ccbGpuAddrs[], uint32_t* ccbSizesInBytes, uint32_t videoOutHandle, uint32_t displayBufferIndex, uint32_t flipMode, int64_t flipArg)
{
	render_context_base::hook_guard guard;

	psrender::wireframe::reset_frame();

	auto* self = instance();

	self->video_out_handle = videoOutHandle;
	if (self->video_out_lazy_init)
		self->lazy_init_non_pm4(videoOutHandle);

	if (self->flags & UsePm4RenderTarget)
	{
		self->capture_flip_render_target(dcbGpuAddrs, dcbSizesInBytes, count, displayBufferIndex);
		self->verify_slot_target(videoOutHandle, displayBufferIndex);
	}

	if (self->depth_scan_running() && (self->flags & StateDestroying) == 0)
	{
		self->observe_depth(dcbGpuAddrs, dcbSizesInBytes, count);
		self->depth_frame_done();
	}

	if (self->flags & UnlockFps)
		sceVideoOutSetFlipRate(self->video_out_handle, 0);

	if (self->flags & FlipModeVSync)
		flipMode = SCE_VIDEO_OUT_FLIP_MODE_VSYNC;

	// Only the flip path that owns the overlay drives the user callback. A game that
	// also calls one of the other two flip entry points would otherwise re-enter ImGui
	// mid-frame; see flip_path in render_context.h.
	if (!self->claim_flip_path(flip_path::gnm_workload) || (self->flags & StateDestroying) || !self->user_callback)
		return self->sceGnmSubmitAndFlipCommandBufferForWorkload_d.invoke<int>(workloadId, count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes, videoOutHandle, displayBufferIndex, flipMode, flipArg);

	// Same as sceGnmSubmitAndFlipCommandBuffers_h: overlay spliced in front of the game's flip packet.
	self->submit_mode = overlay_submit::splice;
	self->dcb_frame_ready = false;
	psrender::wireframe::in_overlay = true;
	self->user_callback(displayBufferIndex);
	psrender::wireframe::in_overlay = false;

	void* new_dcbs[kMaxSubmitDcbs] = {};
	uint32_t new_dcb_sizes[kMaxSubmitDcbs] = {};
	void* new_ccbs[kMaxSubmitDcbs] = {};
	uint32_t new_ccb_sizes[kMaxSubmitDcbs] = {};
	uint32_t new_count = 0;

	int res;
	bool spliced = self->dcb_frame_ready && self->splice_overlay(count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes, new_dcbs, new_dcb_sizes, new_ccbs, new_ccb_sizes, new_count);
	if (spliced)
	{
		bool inserted = false;
		if (self->insert_requested && !self->insert_broken)
		{
			res = self->submit_with_insert([&](uint32_t n, void** d, uint32_t* s, void** c, uint32_t* cs, uint32_t index, uint32_t mode, int64_t arg)
				{ return self->sceGnmSubmitAndFlipCommandBufferForWorkload_d.invoke<int>(workloadId, n, d, s, c, cs, videoOutHandle, index, mode, arg); },
				new_count, new_dcbs, new_dcb_sizes, ccbGpuAddrs ? new_ccbs : nullptr, ccbSizesInBytes ? new_ccb_sizes : nullptr,
				displayBufferIndex, flipArg, inserted);
		}
		if (!inserted)
			res = self->sceGnmSubmitAndFlipCommandBufferForWorkload_d.invoke<int>(workloadId, new_count, new_dcbs, new_dcb_sizes, ccbGpuAddrs ? new_ccbs : nullptr, ccbSizesInBytes ? new_ccb_sizes : nullptr,
				videoOutHandle, displayBufferIndex, flipMode, flipArg);

		// Rejected: nothing of ours reached the GPU, so the slot's label would never be freed (and
		// the overlay stop for good). Release it and submit the game's frame as it was, so the
		// worst case is one frame without the overlay rather than a frame that never flips.
		if (res != SCE_OK)
		{
			self->on_splice_rejected(res);
			spliced = false;
		}
	}
	if (!spliced)
	{
		res = self->sceGnmSubmitAndFlipCommandBufferForWorkload_d.invoke<int>(workloadId, count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes, videoOutHandle, displayBufferIndex, SCE_VIDEO_OUT_FLIP_MODE_VSYNC, flipArg);

		if (res == SCE_OK && self->dcb_frame_ready && self->current_lw_context && self->curr_frame_context)
		{
			auto& cb = self->current_lw_context->m_dcb;
			const uint32_t cur_dwords = static_cast<uint32_t>(cb.m_cmdptr - cb.m_beginptr);
			uint32_t pad_dwords = (8u - (cur_dwords & 7u)) & 7u;
			if (pad_dwords == 1)
				pad_dwords += 8;

			if (pad_dwords >= 2 && cb.reserveSpaceInDwords(pad_dwords))
			{
				const uint32_t nop_count = pad_dwords - 2;
				*cb.m_cmdptr++ = 0xC0001000u | (nop_count << 16);
				for (uint32_t i = 0; i < nop_count + 1; i++)
					*cb.m_cmdptr++ = 0;
			}

			void* our_dcb = cb.m_beginptr;
			uint32_t our_size = static_cast<uint32_t>((uintptr_t)cb.m_cmdptr - (uintptr_t)cb.m_beginptr);
			if (our_dcb && our_size > 0 && (our_size & 0x1F) == 0)
			{
				sce::Gnm::flushGarlic();
				*self->curr_frame_context->context_label = label_active;
				int sub_res = SCE_OK;
				if (self->sceGnmSubmitCommandBuffersForWorkload_d.is_created())
					sub_res = self->sceGnmSubmitCommandBuffersForWorkload_d.invoke<int>(workloadId, 1, &our_dcb, &our_size, nullptr, nullptr);
				else if (self->sceGnmSubmitCommandBuffers_d.is_created())
					sub_res = self->sceGnmSubmitCommandBuffers_d.invoke<int>(1, &our_dcb, &our_size, nullptr, nullptr);
				else
					sub_res = self->current_lw_context->submit();

				if (sub_res != SCE_OK)
				{
					static bool logged_sub_err = false;
					if (!logged_sub_err)
					{
						logged_sub_err = true;
						LOG_ERROR("overlay SubmitCommandBuffersForWorkload failed: 0x%08X (size=%u)\n", sub_res, our_size);
					}
					*self->curr_frame_context->context_label = label_free;
				}
			}
		}
	}

	self->dcb_frame_ready = false;
	self->last_flip_arg = flipArg;
	self->have_last_flip_arg = true;

	if (self->dump_dcb)
		self->dump();
	return res;
}
