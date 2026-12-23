#include "render_context.h"

// SDK stubs this file calls; linked only when this object is (see libpsutil.h).
#pragma comment(lib, "libSceGnm.a")
#pragma comment(lib, "libSceGnmx.a")
#pragma comment(lib, "libSceGpuAddress.a")
#pragma comment(lib, "libSceVideoOut_stub_weak.a")

#include "gnm/gnm_dispatch.h"

#include "imgui_layer.h"
#include "debug_overlay.h"
#include "wireframe.h"

const constexpr psutil::memory::pattern<13> sceVideoOutGet_sig{
	"E8 {????????} 48 85 C0 74 ?? 49 89 C6"
};

eqevent::~eqevent()
{
}

void eqevent::create(const std::string& name)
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

void eqevent::release()
{
	sceKernelDeleteEqueue(equeue);
}

bool eqevent::wait()
{
	SceKernelEvent ev;
	int num;
	sceKernelWaitEqueue(equeue, &ev, 1, &num, nullptr);
	return true;
}

bool render_context::claim_flip_path(flip_path path)
{
	auto owner = flip_path::none;
	if (flip_owner.compare_exchange_strong(owner, path))
	{
		LOG_INFO("overlay bound to flip path %d\n", static_cast<int>(path));
		return true;
	}

	// compare_exchange_strong wrote the current owner back into 'owner' on failure
	return owner == path;
}

bool render_context::create(uint32_t flags, std::function<void(int)> user_callback, std::function<void(ImGuiIO&)> load_fonts_cb)
{
	if (is_initialized())
	{
		return false;
	}

	// Bind the sceGnm* entry points to whichever driver this process has before anything below
	// records a command (see gnm/gnm_dispatch.h). Only libSceGnmDriver_sys means GnmCompositor.
	if (!gnm_dispatch::init())
	{
		LOG_ERROR("no Gnm driver loaded in this process\n");
		return false;
	}
	compositor = gnm_dispatch::is_sys();
	compositor_frames = 0;
	overlay_submitting = false;
	if (compositor)
	{
		LOG_INFO("running in GnmCompositor (%s): %u entry points use local ports, %u are unavailable\n",
			gnm_dispatch::module_name(), gnm_dispatch::ported_count(), gnm_dispatch::missing_count());

		// The compositor owns its video out port, and the struct-offset path would open it.
		if (flags & LegacyVideoOut)
		{
			LOG_WARNING("LegacyVideoOut is not supported in the compositor; using PM4 discovery\n");
			flags &= ~LegacyVideoOut;
		}
	}

	// Publish this instance to the static hook thunks and the ImGui platform backend
	// before anything below (create_allocators / imgui_layer::init) needs to reach it.
	s_active = this;

	// PM4 render-target discovery is the default now; only fall back to the fragile
	// SceVideoOutBuffers struct-offset path when the caller explicitly opts into it.
	if (!(flags & LegacyVideoOut))
		flags |= UsePm4RenderTarget;

	render_context::flags = flags;
	render_context::user_callback = user_callback;
	flip_owner.store(flip_path::none);

	if (!create_allocators(25_MB, 25_MB))
	{
		return false;
	}

	texture::allocator = garlic_memory_allocator;

	debug_ctx.frame_fps_history.resize(120, 0.0f);
	debug_ctx.last_frame_time = sceKernelGetProcessTime();

	release_label = reinterpret_cast<volatile uint64_t*>(garlic_memory_allocator->allocate(sizeof(uint64_t), 8, "release label"));
	*release_label = label_active;

	if (flags & UsePm4RenderTarget)
	{
		// Nothing here comes from SceVideoOutBuffers or the sigscanned handle/get
		// lookups below — video_out_handle is instead filled in from the videoOutHandle
		// parameter the submit hooks already receive (see sce_gnm.cpp), and
		// video_out_info is never touched at all. displayBufferIndex is likewise the
		// natural source of truth for slot identity, but its range isn't known until the
		// game actually submits, and frame_contexts/render_targets have to exist before
		// then, so just use the full slot cap the arrays support; any indices the game
		// never uses simply stay unpopulated/unused.
		video_out_info = nullptr;
		video_out_handle = 0;
		target_count = kMaxFrameContexts;
	}
	else
	{

		auto sceVideoOutGet_addr = sceVideoOutGet_sig.sigscan("sceVideoOutGet", "libSceVideoOut.sprx");
		if (!sceVideoOutGet_addr)
		{
			LOG_ERROR("failed to find sceVideoOutGet address\n");
			return false;
		}

		sceVideoOutGet_addr = psutil::memory::read_offset(sceVideoOutGet_addr);
		video_out_get_fn = (void* (*)(int, int))sceVideoOutGet_addr;

		int32_t vo = sceVideoOutOpen(SCE_USER_SERVICE_USER_ID_SYSTEM, SCE_VIDEO_OUT_BUS_TYPE_MAIN, 0, nullptr);
		if (vo == SCE_VIDEO_OUT_ERROR_RESOURCE_BUSY)
		{
			// Game opened the port before we loaded — grab the handle and populate
			// video_out_info lazily on the first flip instead.
			LOG_WARNING("video out already open, deferring video_out_info to first flip\n");
			video_out_lazy_init = true;
			video_out_info = nullptr;
			target_count = kMaxFrameContexts;
		}
		else if (vo < 0)
		{
			LOG_ERROR("failed to open video out: 0x%08X\n", vo);
			return false;
		}
		else
		{
			video_out_handle = static_cast<uint32_t>(vo);
			LOG_DEBUG("video out handle: 0x%08X\n", video_out_handle);

			auto video_out = video_out_get_fn(video_out_handle, 0);
			if (!video_out)
			{
				LOG_ERROR("failed to get video out info\n");
				return false;
			}

			video_out_info = *(SceVideoOutBuffers**)video_out;

			int buffer_count = 0;
			while (buffer_count < static_cast<int>(kMaxFrameContexts) && video_out_info->buffers[buffer_count].videoBuffer)
				buffer_count++;

			if (buffer_count == 0)
			{
				LOG_ERROR("video out reports no buffers\n");
				return false;
			}

			target_count = buffer_count;
		}
	}

	if (!create_device())
	{
		return false;
	}

	create_render_targets();
	create_contexts();
	create_event_queue();
	gpu_memory_self_test();

	current_lw_context = context;
	prev_frame_index = 0;
	curr_frame_index = 0;
	curr_frame_context = frame_contexts[0];
	prev_frame_context = frame_contexts[1];

	if (flags & FunctionImGui)
		psrender::imgui_layer::init(load_fonts_cb);

	render_context::flags |= StateRunning;

	// The driver module was found (not loaded) by gnm_dispatch::init() above. Hooks go on its
	// exports directly: in the compositor that is libSceGnmDriver_sys, and loading
	// libSceGnmDriver.sprx by name there would start a second driver in a system process.
	const char* gnm_driver_library = sceKernelIsNeoMode() ? "libSceGnmDriverForNeoMode.sprx" : "libSceGnmDriver.sprx";

	auto sce_video_out_handle = sceKernelLoadStartModule("libSceVideoOut.sprx", 0, nullptr, 0, nullptr, nullptr);
	if (sce_video_out_handle < 0)
	{
		LOG_ERROR("failed to load sce video out library: 0x%08X\n", sce_video_out_handle);
		return false;
	}

	// A game only ever calls one of these three flip paths in practice, so there's
	// nothing to pick: hook all three unconditionally — whichever one the game actually uses
	// is the one that fires, and the other two just sit dormant. The compositor only calls
	// sceVideoOutSubmitFlip, and _sys has no ...ForWorkload variants (those just stay unhooked).
	LOG_INFO("hook detour addresses: SubmitAndFlip=%p ForWorkload=%p VideoOut=%p SubmitCB=%p SubmitCBWL=%p\n",
		(void*)sceGnmSubmitAndFlipCommandBuffers_h,
		(void*)sceGnmSubmitAndFlipCommandBuffersForWorkload_h,
		(void*)sceVideoOutSubmitFlip_h,
		(void*)sceGnmSubmitCommandBuffers_h,
		(void*)sceGnmSubmitCommandBuffersForWorkload_h);

	install_driver_hook("sceGnmSubmitAndFlipCommandBuffers", (void*)sceGnmSubmitAndFlipCommandBuffers_h, sceGnmSubmitAndFlipCommandBuffer_d);
	install_driver_hook("sceGnmSubmitAndFlipCommandBuffersForWorkload", (void*)sceGnmSubmitAndFlipCommandBuffersForWorkload_h, sceGnmSubmitAndFlipCommandBufferForWorkload_d);

	detour_manager.create("sceVideoOutSubmitFlip", "libSceVideoOut.sprx", "sceVideoOutSubmitFlip", sceVideoOutSubmitFlip_h, false);
	sceVideoOutSubmitFlip_d = *detour_manager.get("sceVideoOutSubmitFlip");
	sceVideoOutSubmitFlip_d.enable();

	// Plain-submit observers: only needed under UsePm4RenderTarget. Many games separate
	// rendering from the flip — all their rendering DCBs go through sceGnmSubmitCommandBuffers
	// and the flip DCB carries nothing but the present packet, so these are the only hooks
	// that see the render target setup. In the compositor this is where its composite (and so
	// the display buffer about to be flipped) is seen. sceGnmSysSubmitCommandBuffersWithPid is
	// deliberately not observed: those are other processes' buffers.
	if (flags & UsePm4RenderTarget)
	{
		install_driver_hook("sceGnmSubmitCommandBuffers", (void*)sceGnmSubmitCommandBuffers_h, sceGnmSubmitCommandBuffers_d);
		install_driver_hook("sceGnmSubmitCommandBuffersForWorkload", (void*)sceGnmSubmitCommandBuffersForWorkload_h, sceGnmSubmitCommandBuffersForWorkload_d);
	}

	// _sys exports none of the draw entry points (the compositor's own Gnm is linked in).
	if (!compositor)
		install_wireframe_hooks(gnm_driver_library);
	else
	{
		install_driver_hook("sceGnmSysSubmitCommandBuffersWithPid", (void*)sceGnmSysSubmitCommandBuffersWithPid_h, sceGnmSysSubmitCommandBuffersWithPid_d);
		install_driver_hook("sceGnmSysSubmitFlipHandleProxy", (void*)sceGnmSysSubmitFlipHandleProxy_h, sceGnmSysSubmitFlipHandleProxy_d);
	}

	return true;
}

bool render_context::install_driver_hook(const char* name, void* thunk, psutil::hook::detour& out)
{
	const uintptr_t target = gnm_dispatch::driver_export(name);
	if (!target)
	{
		LOG_INFO("%s does not export %s; not hooked\n", gnm_dispatch::module_name(), name);
		return false;
	}

	if (!detour_manager.create(name, target, thunk, false))
	{
		LOG_ERROR("failed to hook %s\n", name);
		return false;
	}

	psutil::hook::detour* d = detour_manager.get(name);
	if (!d)
		return false;

	out = *d;
	out.enable();
	return true;
}
void render_context::release()
{
	if (!is_initialized())
	{
		return;
	}

	if (flags & StateDestroying)
		return;

	// From here on the thunks only forward to the originals (they all check StateDestroying
	// before touching the overlay).
	flags |= StateDestroying;
	has_pending_render_target = false;

	// Order matters. Freeing anything while a game thread is still inside one of our thunks (the
	// render thread is nearly always mid-overlay when this runs) crashes the game, and so does
	// freeing memory the GPU is still reading.
	//  1. no new calls into the thunks;
	disable_hooks();
	//  2. no calls still inside one;
	if (!wait_for_hooks(2000000))
		LOG_WARNING("a hooked call did not return within 2 s; releasing anyway\n");
	//  3. the GPU done with every overlay command buffer it was handed;
	for (frame_context* frame : frame_contexts)
	{
		if (frame && !wait_label(frame->context_label, 500000))
			LOG_WARNING("an overlay command buffer did not retire within 500 ms\n");
	}
	clear_submits();
	//  compositor: our own display buffers off the screen and out of video out (needs the flip trampoline).
	if (compositor)
		release_own_buffers();
	//  4. only now can the trampolines go.
	release_hooks();
	flip_owner.store(flip_path::none);

	// release any flags (imgui)
	// ...
	//
	if (flags & FunctionImGui)
	{
		LOG_INFO("destroying imgui context\n");

		psrender::imgui_layer::shutdown();
	}

	// release all resources
	release_device();
	release_render_targets();
	release_event_queue();
	release_contexts();
	release_allocators();

	s_active = nullptr;

	LOG_INFO("render context cleanup done!\n");
}

bool render_context::begin_frame(int flip_index)
{
	if (!is_initialized())
	{
		return false;
	}

	if (flags & StateDestroying)
		return false;

	// flip_index is the game's displayBufferIndex, so don't trust it to be in range
	if (flip_index < 0 || flip_index >= target_count)
		return false;

	dcb_frame_ready = false;
	frame_begun = false;
	insert_requested = false;

	prev_frame_index = curr_frame_index;
	curr_frame_index = flip_index;
	curr_frame_context = frame_contexts[curr_frame_index];
	prev_frame_context = frame_contexts[prev_frame_index];
	current_lw_context = curr_frame_context->context;

	if (!wait_label(curr_frame_context->context_label, 100000))
	{
		// On SDK 1.x games (e.g., The Playroom), EOP label writeback can be ignored by legacy
		// firmware; after 100ms (6 frames) the tiny overlay DCB is guaranteed done, so reset
		// the label and proceed rather than skipping every frame.
		*curr_frame_context->context_label = label_free;
	}

	current_lw_context->reset();
	current_lw_context->initializeDefaultHardwareState();
	current_lw_context->initializeToDefaultContextState();

	current_lw_context->pushMarker("Frame Start");

	// Compositor own flips (see proxy_flip): a full-buffer copy ahead of the overlay. Blocking, so
	// the draws below only start once it is in memory. CP DMA moves at most ~2 MB per packet.
	// The source is the compositor's composite from this frame's earlier submit: wait for all earlier
	// GPU work and get its writes out of the caches into memory first.
	if (pre_copy.bytes || pre_flush)
		current_lw_context->m_dcb.flushShaderCachesAndWait(sce::Gnm::kCacheActionWriteBackAndInvalidateL1andL2,
			sce::Gnm::kExtendedCacheActionFlushAndInvalidateCbCache | sce::Gnm::kExtendedCacheActionFlushAndInvalidateDbCache,
			sce::Gnm::kStallCommandBufferParserEnable);
	pre_flush = false;

	if (pre_copy.bytes)
	{
		constexpr size_t k_chunk = 1u << 20;
		const uint64_t dst = reinterpret_cast<uint64_t>(pre_copy.dst);
		const uint64_t src = reinterpret_cast<uint64_t>(pre_copy.src);
		for (size_t done = 0; done < pre_copy.bytes; done += k_chunk)
		{
			const size_t n = pre_copy.bytes - done < k_chunk ? pre_copy.bytes - done : k_chunk;
			current_lw_context->m_dcb.dmaData(sce::Gnm::kDmaDataDstMemory, dst + done, sce::Gnm::kDmaDataSrcMemory, src + done,
				static_cast<uint32_t>(n), sce::Gnm::kDmaDataBlockingEnable);
		}
		pre_copy = {};
	}

	sce::Gnm::RenderTarget rt = *curr_frame_context->target;
	rt.setCmaskFastClearEnable(false);

	current_lw_context->setRenderTarget(0, &rt);
	current_lw_context->setRenderTargetMask(0xF);

	current_lw_context->setDepthRenderTarget(nullptr);

	uint32_t viewport_width = 0;
	uint32_t viewport_height = 0;

	if (!get_display_size(viewport_width, viewport_height))
	{
		// Nothing known yet — this can only happen under UsePm4RenderTarget if the
		// game's very first submit had no setRenderTarget packet we could find. Skip
		// drawing rather than set a zero-sized viewport.
		current_lw_context->popMarker();
		return false;
	}

	current_lw_context->setScreenScissor(0, 0, viewport_width, viewport_height);
	current_lw_context->setupScreenViewport(0, 0, viewport_width, viewport_height, 0.5f, 0.5f);

	current_lw_context->popMarker();

	frame_begun = true;
	return true;
}



void render_context::update_frame()
{
	if (!is_initialized())
	{
		return;
	}

	if (flags & StateDestroying)
		return;

	if (flags & FunctionImGui)
	{
		psrender::imgui_layer::new_frame();

		if (flags & FunctionRenderDebug)
		{
			ImGui::Begin("Render Info");
			psrender::debug_overlay::draw_perf(debug_ctx, curr_frame_index);

			if (sce::Gnm::isRazorLoaded())
			{
				ImGui::Separator();

				if (ImGui::Button("Dump DCB"))
				{
					dump_dcb = true;
				}
			}

			ImGui::Separator();

			ImGui::BeginGroup();
			{
				// display video info — only the heading is tinted; body stays default text color
				ImVec4 video_heading_color(0.4f, 0.7f, 1.0f, 1.0f);

				if (flags & UsePm4RenderTarget)
				{
					sce::Gnm::RenderTarget captured;

					ImGui::TextColored(video_heading_color, "Video Info (PM4-captured):");

					if (get_captured_render_target(captured))
					{
						ImGui::Text("Width: %dx%d", captured.getWidth(), captured.getHeight());

						if (ImGui::TreeNode("Render Target Detail"))
						{
							ImGui::Text("Format: 0x%08X", captured.getDataFormat().m_asInt);
							ImGui::Text("Tile Mode: %d", (int)captured.getTileMode());
							ImGui::Text("Pitch: %d px", captured.getPitch());
							ImGui::Text("Base Addr: 0x%p", captured.getBaseAddress());
							ImGui::Text("Slot: displayBufferIndex %d", curr_frame_index);
							ImGui::TreePop();
						}
					}
					else
					{
						ImGui::TextDisabled("Width: <none captured yet>");
					}
				}
				else
				{
					ImGui::TextColored(video_heading_color, "Video Info:");
					uint32_t dbg_w = 0, dbg_h = 0;
					get_display_size(dbg_w, dbg_h);
					ImGui::Text("Width: %dx%d", dbg_w, dbg_h);
					ImGui::Text("Format Bits: 0x%X", video_out_info->formatBits);
				}
			}
			ImGui::EndGroup();

			ImGui::Separator();
			psrender::wireframe::draw_ui();

			ImGui::End();
		}
	}
}

void render_context::end_frame()
{
	if (!is_initialized())
	{
		return;
	}

	if (flags & StateDestroying)
		return;

	// only a frame begin_frame() set up may reach the GPU (never a stale or half-reset DCB)
	if (!frame_begun)
		return;
	frame_begun = false;

	if (flags & FunctionImGui)
	{
		// Compositor own flip, corrected copy: the compositor's frame first, opaque, under everything.
		if (blit_pending)
		{
			blit_pending = false;
			ImDrawList* bg = ImGui::GetBackgroundDrawList();
			bg->AddCallback([](const ImDrawList*, const ImDrawCmd*) {
				auto* self = static_cast<render_context*>(render_context_base::active());
				if (!self || !self->get_current_context())
					return;
				sce::Gnm::BlendControl bc;
				bc.init();
				bc.setBlendEnable(false);
				self->get_current_context()->setBlendControl(0, bc);
			}, nullptr);
			const ImVec2 size = ImGui::GetIO().DisplaySize;
			bg->AddImage(ImTextureRef(reinterpret_cast<ImTextureID>(&blit_texture)), ImVec2(0, 0), size);
			bg->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
		}

		ImGui::Render();
		ImGui_ImplGnm_RenderDrawData(ImGui::GetDrawData(), current_lw_context);

		// An inserted frame gets the same UI: it is never interpolated, so it cannot smear or
		// flicker. The slot's target is pointed at the inserted frame meanwhile, so draw
		// callbacks that bind or sample "the backbuffer" (the glass panel) use it too.
		if (insert_requested)
		{
			sce::Gnm::RenderTarget* const game_target = curr_frame_context->target;
			curr_frame_context->target = &insert_target;

			current_lw_context->setRenderTarget(0, &insert_target);
			current_lw_context->setRenderTargetMask(0xF);
			current_lw_context->setDepthRenderTarget(nullptr);
			ImGui_ImplGnm_RenderDrawData(ImGui::GetDrawData(), current_lw_context);

			current_lw_context->waitForGraphicsWrites(insert_target.getBaseAddress256ByteBlocks(), (insert_target.getSliceSizeInBytes() + 255) / 256,
				sce::Gnm::kWaitTargetSlotCb0, sce::Gnm::kCacheActionWriteBackAndInvalidateL1andL2,
				sce::Gnm::kExtendedCacheActionFlushAndInvalidateCbCache, sce::Gnm::kStallCommandBufferParserEnable);

			curr_frame_context->target = game_target;
			current_lw_context->setRenderTarget(0, game_target);
		}
	}

	// Completion label: flushes the CB caches (the overlay pixels reach memory before anything that
	// follows, i.e. the flip) and marks the slot reusable.
	current_lw_context->writeAtEndOfPipe(sce::Gnm::kEopFlushCbDbCaches, sce::Gnm::kEventWriteDestMemory, (void*)curr_frame_context->context_label, sce::Gnm::kEventWriteSource64BitsImmediate,
		label_free, sce::Gnm::kCacheActionNone, sce::Gnm::kCachePolicyBypass);

	if (submit_mode == overlay_submit::splice)
	{
		// The flip hook splices this DCB (plus the game's flip packet) into the game's own submit.
		dcb_frame_ready = true;
	}
	else
	{
		*curr_frame_context->context_label = label_active;
		if (current_lw_context->submit() != SCE_OK)
			*curr_frame_context->context_label = label_free;
		else
			own_submit_ok = true;
	}
}

void render_context::request_inserted_flip(uint32_t display_index, const sce::Gnm::RenderTarget& target)
{
	if (!frame_begun)
		return;
	insert_requested = true;
	insert_index     = display_index;
	insert_target    = target;
}

void render_context::stall()
{
	// bounded: never hang the game's present thread on a lost label
	if (curr_frame_context && !wait_label(curr_frame_context->context_label, 100000))
		LOG_WARNING("overlay did not complete within 100 ms\n");
}

void render_context::advance_frame()
{
	prev_frame_index = curr_frame_index;
	curr_frame_index = (curr_frame_index + 1) % target_count;

	prev_frame_context = frame_contexts[prev_frame_index];
	curr_frame_context = frame_contexts[curr_frame_index];
}

texture render_context::create_texture(const std::string& file, bool should_use_cache)
{
	texture tex(file, should_use_cache);
	textures.push_back(tex);

	return tex;
}

bool render_context::is_target_srgb()
{
	return target_is_srgb;
}

bool render_context::get_display_size(uint32_t& out_width, uint32_t& out_height)
{
	if (flags & UsePm4RenderTarget)
	{
		sce::Gnm::RenderTarget captured;
		if (!get_captured_render_target(captured))
			return false;

		out_width = captured.getWidth();
		out_height = captured.getHeight();
		return true;
	}

	SceVideoOutResolutionStatus res_status{};
	if (sceVideoOutGetResolutionStatus(video_out_handle, &res_status) == SCE_OK)
	{
		out_width = res_status.fullWidth;
		out_height = res_status.fullHeight;
		return true;
	}

	return false;
}

void render_context::dump_render_targets()
{
	for (int i = 0; i < render_targets.size(); i++)
	{
		auto& target = render_targets[i];
		LOG_INFO("Render Target %d:\n", i);
		LOG_INFO("  Width: %d\n", target.getWidth());
		LOG_INFO("  Height: %d\n", target.getHeight());
		LOG_INFO("  Format: %d\n", target.getDataFormat());
		LOG_INFO("  Tile Mode: %d\n", target.getTileMode());
	}
}

// One LightweightGfxContext with its own command and resource buffers (one per display slot).
static sce::Gnmx::LightweightGfxContext* create_lw_context(psutil::memory::direct_memory_allocator* onion)
{
	constexpr int k_command_buffer_size = 2_MB;
	const uint32_t k_num_batches = 100;
	const uint32_t resource_buffer_size = sce::Gnmx::LightweightConstantUpdateEngine::computeResourceBufferSize(sce::Gnmx::LightweightConstantUpdateEngine::kResourceBufferGraphics, k_num_batches);

	void* draw_command_buffer = onion->allocate(k_command_buffer_size, 4, "draw command buffer");
	if (!draw_command_buffer)
	{
		LOG_ERROR("failed to allocate draw command buffer\n");
		return nullptr;
	}

	void* resource_buffer = onion->allocate(resource_buffer_size, 4, "resource buffer");
	if (!resource_buffer)
	{
		LOG_ERROR("failed to allocate resource buffer\n");
		return nullptr;
	}

	auto device = new sce::Gnmx::LightweightGfxContext();
	device->init(draw_command_buffer, k_command_buffer_size, resource_buffer, resource_buffer_size, nullptr);
	return device;
}

void render_context::gpu_memory_self_test()
{
	const bool garlic_flex = garlic_memory_allocator && garlic_memory_allocator->flexible;
	const bool onion_flex  = onion_memory_allocator && onion_memory_allocator->flexible;
	const char* kinds = garlic_flex && onion_flex ? "both flexible" : garlic_flex ? "garlic flexible, onion direct"
		: onion_flex ? "garlic direct, onion flexible" : "both direct";

	auto* label = reinterpret_cast<volatile uint64_t*>(garlic_memory_allocator->allocate(sizeof(uint64_t), 8, "gpu self test"));
	if (!context || !label)
	{
		LOG_ERROR("gpu self test (%s): no context or no memory for the label\n", kinds);
		return;
	}

	constexpr uint64_t k_value = 0x0BADC0DE5EEDF00Dull;
	*label = 0;

	// The command buffer itself lives in the onion pool (create_lw_context), so the GPU fetching it
	// tests onion; the EOP write tests garlic.
	context->reset();
	context->writeAtEndOfPipe(sce::Gnm::kEopFlushCbDbCaches, sce::Gnm::kEventWriteDestMemory, (void*)label, sce::Gnm::kEventWriteSource64BitsImmediate,
		k_value, sce::Gnm::kCacheActionNone, sce::Gnm::kCachePolicyBypass);
	const int submitted = context->submit();

	const uint64_t start = sceKernelGetProcessTime();
	while (submitted == SCE_OK && *label != k_value && sceKernelGetProcessTime() - start < 500000)
		sceKernelUsleep(100);
	const uint64_t took = sceKernelGetProcessTime() - start;
	const uint64_t seen = *label;

	context->reset();
	garlic_memory_allocator->free((void*)label);

	if (submitted != SCE_OK)
		snprintf(self_test_line, sizeof(self_test_line), "%s: submit refused 0x%08X", kinds, submitted);
	else if (seen == k_value)
		snprintf(self_test_line, sizeof(self_test_line), "%s: PASSED, the GPU read our command buffer and wrote our memory in %llu us",
			kinds, (unsigned long long)took);
	else
		snprintf(self_test_line, sizeof(self_test_line), "%s: FAILED, value 0x%016llX after %llu us (the GPU did not run it or could not write there)",
			kinds, (unsigned long long)seen, (unsigned long long)took);

	if (seen == k_value && submitted == SCE_OK)
		LOG_INFO("gpu self test: %s\n", self_test_line);
	else
		LOG_ERROR("gpu self test: %s\n", self_test_line);
}

bool render_context::create_device()
{
	// slot 0's context; create_contexts() adds one per further slot
	context = create_lw_context(onion_memory_allocator);
	return context != nullptr;
}

bool render_context::wait_label(volatile uint64_t* label, uint32_t timeout_us)
{
	if (static_cast<uint64_t>(*label) == label_free)
		return true;

	const uint64_t start = sceKernelGetProcessTime();
	while (static_cast<uint64_t>(*label) != label_free)
	{
		if (sceKernelGetProcessTime() - start > timeout_us)
			return false;
		sceKernelUsleep(20);
	}
	return true;
}

// Can the CPU read [p, p + n)? (the game's command buffers are normally CPU-visible; be careful anyway)
//
// The range may span several mappings: sceKernelQueryMemoryProtection reports one mapping at a time,
// and a game's command buffers regularly straddle the boundary between two adjacent ones. Requiring
// the whole range to sit in the first mapping (as an earlier version did) failed on exactly those
// frames, so the flip packet was intermittently "not found" and the overlay skipped: the flicker.
static bool cpu_readable(const void* p, size_t n)
{
	uintptr_t       at = (uintptr_t)p;
	const uintptr_t end = at + n;

	for (int mappings = 0; at < end && mappings < 64; mappings++)
	{
		void* region_start = nullptr;
		void* region_end = nullptr;
		int   prot = 0;

		if (sceKernelQueryMemoryProtection(reinterpret_cast<void*>(at), &region_start, &region_end, &prot) != SCE_OK)
			return false;
		if ((uintptr_t)region_start > at || (uintptr_t)region_end <= at || !(prot & SCE_KERNEL_PROT_CPU_READ))
			return false;

		at = (uintptr_t)region_end;
	}

	return at >= end;
}

// The flip packet prepareFlip*() leaves for the driver to patch at submitAndFlip time. The check
// below is the driver's own (libSceGnmDriver, the function that prints "GnmDriver Error: Cannot
// find 'prepareFlip packet'"): it looks ONLY at the last DCB of the submit, ONLY at
// dword (size_in_dwords - 64), and requires header == 0xC03E1000 (64-dword type-3 NOP) and a
// marker of 0x68750777 (prepareFlip), ...78 (with label), ...80 / ...81 (with EOP interrupt).
// Anything else is rejected, so the packet must be the final 64 dwords of our spliced DCB.
//
// Do not scan for the packet: the driver patches it in place to "C0033700 ... C0391000 68750776"
// (or C0341000 / C0331000 variants), and prepareFlip only rewrites the first dwords of the body
// on reuse. A backward scan then hits that stale inner NOP first, which matches a loose
// "NOP + 0x687507xx" test, and we would copy a 54/59-dword fragment that the driver rejects.
static constexpr uint32_t kFlipDwords = 64;
static constexpr uint32_t kFlipHeader = 0xC03E1000u;

static bool is_flip_marker(uint32_t m)
{
	return m == 0x68750777u || m == 0x68750778u || m == 0x68750780u || m == 0x68750781u;
}

// Finds the flip packet where the driver will look for it: the last 64 dwords of the last DCB.
static bool find_flip_packet(void* const dcbs[], const uint32_t* sizes, uint32_t count,
	uint32_t& out_dcb, uint32_t& out_offset, uint32_t& out_dwords)
{
	const uint32_t d = count - 1;
	if (!dcbs[d] || sizes[d] < kFlipDwords * 4 || (sizes[d] & 3))
		return false;

	const uint32_t  offset = sizes[d] / 4 - kFlipDwords;
	const uint32_t* p      = static_cast<const uint32_t*>(dcbs[d]) + offset;

	if (!cpu_readable(p, kFlipDwords * 4) || p[0] != kFlipHeader || !is_flip_marker(p[1]))
		return false;

	out_dcb    = d;
	out_offset = offset;
	out_dwords = kFlipDwords;
	return true;
}

void render_context::on_splice_rejected(int result)
{
	static uint32_t rejected = 0;
	if (rejected++ % 300 == 0)
		LOG_WARNING("driver rejected the spliced flip submit (0x%08X); resubmitted the game's frame without the overlay (%u so far)\n",
			result, rejected);

	if (curr_frame_context)
		*curr_frame_context->context_label = label_free;
}

bool render_context::splice_overlay(uint32_t count, void* dcbs[], uint32_t* sizes, void* ccbs[], uint32_t* ccb_sizes,
	void* out_dcbs[], uint32_t out_sizes[], void* out_ccbs[], uint32_t out_ccb_sizes[], uint32_t& out_count)
{
	// Every frame that ends up here without an overlay flickers, so skips are counted and reported
	// periodically rather than once.
	static uint32_t skipped = 0;
	auto skip = [&](const char* why)
		{
			if (skipped++ % 300 == 0)
				LOG_WARNING("overlay not spliced into the flip (%s); %u frame(s) skipped so far\n", why, skipped);
			return false;
		};

	if (count == 0 || !dcbs || !sizes)
		return skip("empty submit");

	uint32_t k = 0, offset = 0, flip_dwords = 0;
	if (!find_flip_packet(dcbs, sizes, count, k, offset, flip_dwords))
	{
		// Never submit without the game's flip packet in our (last) DCB: the driver rejects the whole
		// submit, the frame never flips and the game hangs. Report what the end of the submit holds
		// (first few times only) so the packet can be identified.
		static uint32_t dumps = 0;
		const uint32_t last = count - 1;
		if (dumps < 3 && dcbs[last] && sizes[last] >= 64 && cpu_readable(dcbs[last], sizes[last]))
		{
			dumps++;
			const uint32_t* b = static_cast<const uint32_t*>(dcbs[last]);
			const uint32_t  n = sizes[last] / 4;
			LOG_WARNING("no flip packet in %u dcb(s); last dcb %u dwords. NOP headers in it:\n", count, n);
			for (uint32_t i = 0; i + 1 < n; i++)
				if ((b[i] & 0xC000FF00u) == 0xC0001000u)
					LOG_WARNING("  +%u: %08X %08X\n", i, b[i], b[i + 1]);
		}
		return skip("no prepareFlip packet found");
	}

	// Layout: the game's DCBs before the last, the last one up to the packet, then ours (overlay +
	// the game's flip packet as its final 64 dwords, which is where the driver looks for it).
	const uint32_t n_out = count + (offset > 0 ? 1 : 0);
	if (n_out > kMaxSubmitDcbs)
		return skip("too many command buffers in the submit");

	const uint32_t* packet = static_cast<const uint32_t*>(dcbs[k]) + offset;

	auto& cb = current_lw_context->m_dcb;
	if (!cb.reserveSpaceInDwords(flip_dwords))
		return skip("overlay command buffer full");
	memcpy(cb.m_cmdptr, packet, flip_dwords * 4);
	cb.m_cmdptr += flip_dwords;

	void* our_dcb = cb.m_beginptr;
	uint32_t our_size = static_cast<uint32_t>((uintptr_t)cb.m_cmdptr - (uintptr_t)cb.m_beginptr);

	uint32_t n = 0;
	auto push = [&](void* dcb, uint32_t size, void* ccb, uint32_t ccb_size)
		{
			out_dcbs[n] = dcb;
			out_sizes[n] = size;
			out_ccbs[n] = ccb;
			out_ccb_sizes[n] = ccb_size;
			n++;
		};

	for (uint32_t i = 0; i < k; i++)
		push(dcbs[i], sizes[i], ccbs ? ccbs[i] : nullptr, ccb_sizes ? ccb_sizes[i] : 0);

	if (offset > 0)
	{
		push(dcbs[k], offset * 4, ccbs ? ccbs[k] : nullptr, ccb_sizes ? ccb_sizes[k] : 0);
		push(our_dcb, our_size, nullptr, 0);
	}
	else
	{
		// The game's DCB started with the flip packet, so ours takes its place. Its CCB, if any,
		// went with a DCB that held nothing but the flip, so it is dropped as before.
		push(our_dcb, our_size, nullptr, 0);
	}

	for (uint32_t i = k + 1; i < count; i++)
		push(dcbs[i], sizes[i], ccbs ? ccbs[i] : nullptr, ccb_sizes ? ccb_sizes[i] : 0);

	out_count = n;

	// the EOP write recorded by end_frame() sets it back to label_free
	*curr_frame_context->context_label = label_active;
	return true;
}



// The buffer video out has registered for display index `slot`, read through the same private
// SceVideoOutBuffers layout the legacy path uses. Diagnostic only: every pointer is checked for
// readability first, and a null return just means "cannot tell".
void* render_context::registered_display_buffer(uint32_t video_handle, uint32_t slot)
{
	if (!video_out_get_resolved)
	{
		video_out_get_resolved = true;

		if (!video_out_get_fn)
		{
			auto addr = sceVideoOutGet_sig.sigscan("sceVideoOutGet", "libSceVideoOut.sprx");
			if (addr)
				video_out_get_fn = (void* (*)(int, int))psutil::memory::read_offset(addr);
			else
				LOG_WARNING("pm4 check: sceVideoOutGet not found, cannot compare against registered display buffers\n");
		}
	}

	if (!video_out_get_fn || slot >= 5)
		return nullptr;

	void* vo = video_out_get_fn(static_cast<int>(video_handle), 0);
	if (!vo || !cpu_readable(vo, sizeof(void*)))
		return nullptr;

	auto* info = *static_cast<SceVideoOutBuffers**>(vo);
	if (!info || !cpu_readable(&info->buffers[slot], sizeof(SceVideoOutBuffer)))
		return nullptr;

	return info->buffers[slot].videoBuffer;
}

void render_context::verify_slot_target(uint32_t video_handle, uint32_t slot)
{
	if (slot >= kMaxFrameContexts || !render_target_slot_captured[slot] || render_target_slot_verified[slot])
		return;
	render_target_slot_verified[slot] = true;

	void* captured = render_targets[slot].getBaseAddress();
	void* registered = registered_display_buffer(video_handle, slot);

	if (!registered)
	{
		LOG_WARNING("pm4 check: display buffer %u -> 0x%p, no registered buffer to compare with\n", slot, captured);
		return;
	}

	if (registered == captured)
	{
		LOG_INFO("pm4 check: display buffer %u -> 0x%p matches the registered display buffer\n", slot, captured);
		return;
	}

	// Captured as another slot's buffer: the right surface is one the game renders into, just the
	// wrong one for this index. Point this slot at its own buffer; format, size and tiling are the
	// same for every display buffer. Compression metadata belongs to the other surface, so it is
	// dropped (a buffer being flipped has none outstanding).
	for (uint32_t other = 0; other < kMaxFrameContexts; other++)
	{
		if (other != slot && render_target_slot_captured[other] && render_targets[other].getBaseAddress() == registered)
		{
			LOG_WARNING("pm4 check: display buffer %u was captured as 0x%p but is 0x%p (display buffer %u's capture); corrected\n",
				slot, captured, registered, other);

			render_targets[slot].setBaseAddress(registered);
			render_targets[slot].setCmaskFastClearEnable(false);
			render_targets[slot].setFmaskCompressionEnable(false);
			return;
		}
	}

	// Not a surface PM4 discovery has seen. Left alone: drawing to an address read through private
	// struct offsets would page-fault the GPU if those offsets are wrong.
	LOG_WARNING("pm4 check: display buffer %u -> PM4 captured 0x%p but video out shows 0x%p; the overlay is drawn into a surface that is not displayed\n",
		slot, captured, registered);
}

bool render_context::create_render_targets()
{
	render_targets.resize(get_target_count());

	if ((flags & UsePm4RenderTarget) || video_out_lazy_init)
	{
		// Left default-constructed (invalid) — populated live from the game's PM4
		// stream (UsePm4RenderTarget) or on the first flip once we have the handle
		// (video_out_lazy_init). Either way, the hooks fill them in before use.
		return true;
	}

	for (int i = 0; i < get_target_count(); i++)
	{
		auto buffer = video_out_info->buffers[i].videoBuffer;
		auto format = sce::Gnm::kDataFormatR8G8B8A8UnormSrgb;

		target_is_srgb = true;

		switch (video_out_info->formatBits)
		{
		case 0x80000000:
			format = sce::Gnm::kDataFormatB8G8R8A8UnormSrgb;
			target_is_srgb = true;
			break;
		case 0x88000000:
			format = sce::Gnm::kDataFormatB10G10R10A2Unorm;
			target_is_srgb = false;
			break;
		}

		auto& target = render_targets[i];
		sce::Gnm::RenderTarget rt;
		sce::Gnm::TileMode tileMode;
		sce::GpuAddress::computeSurfaceTileMode(sce::Gnm::getGpuMode(), &tileMode, sce::GpuAddress::kSurfaceTypeColorTargetDisplayable, format, 1);

		sce::Gnm::RenderTargetSpec spec;
		spec.init();
		SceVideoOutResolutionStatus rt_res{};
		sceVideoOutGetResolutionStatus(video_out_handle, &rt_res);
		spec.m_width = rt_res.fullWidth;
		spec.m_height = rt_res.fullHeight;
		spec.m_pitch = 0;
		spec.m_numSlices = 1;
		spec.m_colorFormat = format;
		spec.m_colorTileModeHint = tileMode;
		spec.m_minGpuMode = sce::Gnm::getGpuMode();
		spec.m_numSamples = sce::Gnm::kNumSamples1;
		spec.m_numFragments = sce::Gnm::kNumFragments1;
		rt.init(&spec);
		rt.setBaseAddress(buffer);

		target = rt;
	}

	return true;
}
bool render_context::create_event_queue()
{
	eop_event_queue.create("render context eop event queue");
	sce::Gnm::addEqEvent(eop_event_queue.equeue, sce::Gnm::kEqEventGfxEop, nullptr);

	return true;
}
bool render_context::create_contexts()
{
	for (int i = 0; i < target_count; i++)
	{
		auto frame = new frame_context();
		frame->context = i == 0 ? context : create_lw_context(onion_memory_allocator);
		if (!frame->context)
		{
			delete frame;
			return false;
		}
		frame->target = &render_targets[i];

		frame->context_label = reinterpret_cast<volatile uint64_t*>(garlic_memory_allocator->allocate(sizeof(uint64_t), 8, "context label"));
		*frame->context_label = label_free;

		frame_contexts[i] = frame;
	}

	prev_frame_context = frame_contexts[0];
	curr_frame_context = frame_contexts[1];

	return true;
}

void render_context::clear_submits()
{
	// `context` is slot 0's overlay context: start it empty, or submit() would replay that slot's
	// last overlay, flip packet and all.
	context->reset();

	*release_label = label_active;
	context->writeAtEndOfPipe(sce::Gnm::kEopCbDbReadsDone, sce::Gnm::kEventWriteDestMemory, (void*)release_label, sce::Gnm::kEventWriteSource64BitsImmediate, label_free, sce::Gnm::kCacheActionNone, sce::Gnm::kCachePolicyBypass);

	// Queued behind everything already submitted, so once it lands the GPU is done with all of it.
	if (context->submit() != SCE_OK || !wait_label(release_label, 500000))
		LOG_WARNING("release fence did not complete; freeing anyway\n");

	garlic_memory_allocator->free((void*)release_label);
}

void render_context::disable_hooks()
{
	psutil::hook::detour* detours[] =
	{
		&sceGnmSubmitAndFlipCommandBuffer_d,
		&sceGnmSubmitAndFlipCommandBufferForWorkload_d,
		&sceVideoOutSubmitFlip_d,
		&sceGnmSubmitCommandBuffers_d,
		&sceGnmSubmitCommandBuffersForWorkload_d,
		&sceGnmSysSubmitCommandBuffersWithPid_d,
		&sceGnmSysSubmitFlipHandleProxy_d,
		&wireframe_detours.drawIndex,
		&wireframe_detours.drawIndexAuto,
		&wireframe_detours.drawIndexIndirect,
		&wireframe_detours.drawOpaqueAuto,
		&wireframe_detours.drawIndexOffset,
		&wireframe_detours.drawIndexMultiInstanced,
		&wireframe_detours.drawIndirect,
		&wireframe_detours.drawIndexIndirectCountMulti,
		&wireframe_detours.drawIndirectCountMulti,
	};

	for (psutil::hook::detour* d : detours)
		if (d->is_created())
			d->disable();
}

void render_context::release_hooks()
{
	detour_manager.clear();
}
void render_context::release_device()
{
	if (context)
	{
		delete context;

		LOG_DEBUG("device released\n");
	}
}
void render_context::release_render_targets()
{
	render_targets.clear();

	has_captured_render_target = false;
	for (uint32_t i = 0; i < kMaxFrameContexts; i++)
	{
		render_target_slot_captured[i] = false;
		render_target_slot_verified[i] = false;
	}
}
void render_context::release_event_queue()
{
	eop_event_queue.release();
	LOG_DEBUG("event queue released\n");

}
void render_context::release_contexts()
{
	LOG_DEBUG("contexts released\n");

	prev_frame_context = nullptr;
	curr_frame_context = nullptr;

	for (auto& frame : frame_contexts)
	{
		if (frame)
		{
			garlic_memory_allocator->free((void*)frame->context_label);
			if (frame->context != context)
				delete frame->context;	// slot 0's is `context`, deleted by release_device()

			delete frame;
			frame = nullptr;
		}
	}
}

void render_context::dump()
{
	LOG_INFO("dumping render context state...\n");
	for (int i = 0; i < target_count; i++)
	{
		auto frame = frame_contexts[i];
		LOG_INFO("Frame Context %d:\n", i);
		LOG_INFO("  Target: %p\n", frame->target);
		LOG_INFO("  Context Label: %p (Value: %llu)\n", frame->context_label, static_cast<uint64_t>(*frame->context_label));
	}
	LOG_INFO("Render Targets:\n");
	for (int i = 0; i < get_target_count(); i++)
	{
		auto& target = render_targets[i];
		LOG_INFO("  Target %d: Width: %d, Height: %d, Format: 0x%X\n", i, target.getWidth(), target.getHeight(), target.getDataFormat());
	}

	if (sce::Gnm::isRazorLoaded())
	{
		LOG_INFO("Razor is loaded. Dumping DCB...\n");

		void* dcb_gpu_addr = (void*)current_lw_context->m_dcb.m_beginptr;
		auto size_in_dwords = (uint32_t)((size_t)current_lw_context->m_dcb.m_cmdptr - (size_t)current_lw_context->m_dcb.m_beginptr);
		sce::Gnm::captureImmediate("/data/gpu_capture.rzsr", 1, &dcb_gpu_addr, &size_in_dwords, nullptr, nullptr);
	}

	LOG_INFO("Render context dump complete.\n");

	dump_dcb = false;
}

void render_context::lazy_init_non_pm4(uint32_t handle)
{
	if (!video_out_lazy_init || !video_out_get_fn)
		return;

	video_out_handle = handle;

	auto video_out = video_out_get_fn(static_cast<int>(handle), 0);
	if (!video_out)
	{
		LOG_WARNING("lazy video out init: sceVideoOutGet returned null\n");
		return;
	}

	video_out_info = *(SceVideoOutBuffers**)video_out;
	video_out_lazy_init = false;

	// Recount real buffer slots now that we have the struct, then repopulate the
	// render targets that were left default-constructed in create_render_targets().
	int buffer_count = 0;
	while (buffer_count < static_cast<int>(kMaxFrameContexts) && video_out_info->buffers[buffer_count].videoBuffer)
		buffer_count++;

	if (buffer_count > 0)
		target_count = buffer_count;

	create_render_targets();

	LOG_INFO("lazy video out init complete: handle=0x%08X, %d buffers\n", handle, target_count);
}
