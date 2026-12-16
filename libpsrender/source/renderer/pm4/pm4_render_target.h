#pragma once

#include <gnm.h>

// Reads GNM draw command buffers (DCBs) as submitted by the game and reconstructs
// render target(s) set via CB_COLORn_* context registers (i.e. calls to
// GfxContext::setRenderTarget), directly from the PM4 command stream instead of
// relying on private/reverse-engineered structs like SceVideoOutBuffers.
//
// The scan follows IT_INDIRECT_BUFFER chains, because Gnmx splits a frame's command
// buffer into segments and the buffer handed to a submit call is often only the first
// of them. It also shadows the CB_COLORn_* registers across packets rather than
// expecting one packet to carry a whole target: setRenderTarget() emits its 14
// registers as more than one IT_SET_CONTEXT_REG. All 8 MRT slots are tracked, and the
// shadow is only sampled at draw packets, where the register state is coherent.
namespace pm4
{
	// What one scan turned up.
	struct scan_result
	{
		// Largest target by area seen anywhere in the submit — the best guess at the
		// primary scene target.
		sce::Gnm::RenderTarget largest{};

		// Colour slot 0 as it stood at the last draw of the submit. For the submit that
		// ends a frame that is the final pass's target, i.e. the buffer about to be
		// flipped, which is normally what an overlay wants to draw into. Prefer this
		// over 'largest', which among several same-size targets keeps whichever was
		// bound first (typically a G-buffer, not the back buffer).
		sce::Gnm::RenderTarget last{};

		bool has_largest = false;
		bool has_last    = false;
	};

	// Scans every DCB in a single submit call — either a plain
	// sceGnmSubmitCommandBuffers(ForWorkload) or a
	// sceGnmSubmitAndFlipCommandBuffer(s)/ForWorkload.
	//
	// Returns false if no render target could be found (e.g. this submit carries no
	// rendering, or the PM4 stream was malformed/truncated), and logs a one-time
	// breakdown of what the scan did see when that happens.
	bool find_render_targets(void* const dcbGpuAddrs[], const uint32_t dcbSizesInBytes[], uint32_t count, scan_result& out);

	// Convenience wrapper for callers that only want the largest target.
	bool find_largest_render_target(void* const dcbGpuAddrs[], const uint32_t dcbSizesInBytes[], uint32_t count, sce::Gnm::RenderTarget& outTarget);

	// ── Depth buffers ────────────────────────────────────────────────────────
	// A depth buffer some draw rendered with, from the DB_* context registers as they
	// stood at that draw.
	struct depth_target
	{
		uint64_t address   = 0;   // DB_Z_READ_BASE
		uint32_t pitch     = 0;   // padded, in pixels (DB_DEPTH_SIZE)
		uint32_t height    = 0;   // padded
		uint64_t slice_pixels = 0;   // DB_DEPTH_SLICE: what the buffer actually spans, >= pitch * height
		uint32_t format    = 0;   // DB_Z_INFO.FORMAT: 1 Z16, 3 Z32_FLOAT
		uint32_t tile_mode = 0;   // DB_Z_INFO.TILE_MODE_INDEX
		uint32_t samples   = 0;   // DB_Z_INFO.NUM_SAMPLES (log2)
		bool     htile     = false;   // DB_Z_INFO.TILE_SURFACE_ENABLE: may hold compressed tiles
		bool     htile_tc  = false;   // DB_HTILE_SURFACE.TC_COMPATIBLE: compressed tiles can be sampled
		uint32_t draws     = 0;   // draws that used it, across everything scanned

		// The DB registers as they stood at the first draw that used it, in
		// sce::Gnm::DepthRenderTarget::m_regs order, and which of them had been seen.
		// With all of them, Gnm itself can describe the surface (pipe configuration, bank
		// and macro-tile parameters in DB_DEPTH_INFO included) rather than us guessing it.
		static constexpr uint32_t kNumRegs = 12;
		uint32_t regs[kNumRegs] = {};
		uint32_t regs_written   = 0;

		// The viewports draws with it used, with how many draws each. The most used one
		// says where in the buffer the scene actually is (a scene rendered at a dynamic
		// resolution sits in a corner of a full-size buffer); one-off full-buffer passes
		// such as clears do not outvote it.
		struct viewport
		{
			float    x = 0, y = 0, w = 0, h = 0;
			uint32_t draws = 0;
		};
		static constexpr uint32_t kMaxViewports = 4;
		viewport viewports[kMaxViewports];

		// Merges another tally of viewports into this one.
		void add_viewport(const viewport& v)
		{
			if (v.draws == 0)
				return;

			viewport* least = &viewports[0];
			for (viewport& mine : viewports)
			{
				if (mine.draws && mine.x == v.x && mine.y == v.y && mine.w == v.w && mine.h == v.h)
				{
					mine.draws += v.draws;
					return;
				}
				if (mine.draws < least->draws)
					least = &mine;
			}
			if (v.draws > least->draws)
				*least = v;
		}

		// The most used viewport; zero size if none was seen.
		viewport main_viewport() const
		{
			viewport best;
			for (const viewport& v : viewports)
				if (v.draws > best.draws)
					best = v;
			return best;
		}
	};

	struct depth_list
	{
		static constexpr uint32_t kMax = 16;
		depth_target items[kMax];
		uint32_t     count = 0;
		uint32_t     rejected = 0;   // draws whose depth registers did not add up (see record_depth)

		// What the scan saw, for when it finds nothing.
		uint32_t     draws       = 0;   // draws scanned
		uint32_t     db_writes   = 0;   // depth register writes
		uint32_t     incomplete  = 0;   // draws before the address/format/size had all been seen
		uint32_t     depth_draws = 0;   // draws with depth on
		uint32_t     seen_mask   = 0;   // which depth registers had been written by some draw

		// The depth registers as the last scanned submit left them. The GPU keeps context
		// registers from one submit to the next, and engines may bind a depth buffer in one
		// submit and draw with it in another, so a search carries them over.
		uint32_t     carry[16]     = {};
		uint32_t     carry_written = 0;
	};

	// Scans a submit for every depth buffer its draws use, adding to (and counting
	// draws into) `inout`, deduplicated by address.
	void find_depth_targets(void* const dcbGpuAddrs[], const uint32_t dcbSizesInBytes[], uint32_t count, depth_list& inout);
}
