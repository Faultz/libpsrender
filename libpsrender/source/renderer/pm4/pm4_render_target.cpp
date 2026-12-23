#include "pm4_render_target.h"

#include <algorithm>
#include <string.h>
#include <math.h>

#include <libpsutil.h>

namespace pm4
{
	namespace
	{
		// PM4 type-3 opcodes, and the dword-address base of the context register space
		// (0xA000) — standard across GCN, not specific to any SDK.
		constexpr uint32_t kOpSetContextReg       = 0x69;
		constexpr uint32_t kOpIndirectBuffer      = 0x3F; // IT_INDIRECT_BUFFER_CIK, also used to chain DCB segments
		constexpr uint32_t kOpIndirectBufferConst = 0x33;

		constexpr uint32_t kContextRegBase = 0xA000;

		// CB_COLOR0_BASE as an offset into context register space, the stride between
		// consecutive CB_COLORn_* register blocks, and how many MRT slots exist.
		constexpr uint32_t kCbColorBaseReg = mmCB_COLOR0_BASE - kContextRegBase;
		constexpr uint32_t kRegsPerSlot    = 0x0F;
		constexpr uint32_t kNumSlots       = 8;

		// The 14 contiguous CB_COLOR0_* registers a RenderTarget's hardware description
		// spans. RenderTarget::m_regs[0..13] holds them in exactly this order, so a
		// slot's captured registers can be memcpy'd straight into m_regs. m_regs[14] is
		// unused and m_regs[15] (width/height) is software-only and never appears in the
		// PM4 stream.
		constexpr uint32_t kNumHwRegs = (mmCB_COLOR0_DCC_BASE - mmCB_COLOR0_BASE) + 1;

		// BASE..ATTRIB (address, pitch, slice, view, info, tile mode) is all we need to
		// reconstruct a target; the rest (DCC, CMASK/FMASK, fast-clear) is only written
		// when those features are actually enabled.
		constexpr uint32_t kMinRequiredRegs = (mmCB_COLOR0_ATTRIB - mmCB_COLOR0_BASE) + 1;
		constexpr uint32_t kMinRequiredMask = (1u << kMinRequiredRegs) - 1;

		// Draw and dispatch opcodes. Register state is only guaranteed coherent at a
		// draw: Gnm's setRenderTarget() measures 18 dwords for a non-null target, which
		// is two IT_SET_CONTEXT_REG packets rather than one 16-dword packet covering all
		// 14 registers, so sampling mid-sequence can pair a new base address with a
		// stale pitch.
		bool is_draw_opcode(uint32_t opcode)
		{
			switch (opcode)
			{
			case 0x24: // IT_DRAW_INDIRECT
			case 0x27: // IT_DRAW_INDEX_2
			case 0x29: // IT_DRAW_INDEX_INDIRECT
			case 0x2D: // IT_DRAW_INDEX_AUTO
			case 0x35: // IT_DRAW_INDEX_OFFSET_2
			case 0x58: // IT_DRAW_INDIRECT_MULTI
			case 0x59: // IT_DRAW_INDEX_INDIRECT_MULTI
				return true;
			default:
				return false;
			}
		}

		// Guards against a malformed or self-referential chain running us off into the
		// weeds. A frame's DCB is commonly split into a good number of segments, so the
		// depth cap has to be generous; the dword budget is the real backstop.
		constexpr uint32_t kMaxChainDepth = 64;
		constexpr uint32_t kMaxIbDwords   = 16u * 1024 * 1024;
		constexpr uint64_t kScanBudget    = 64ull * 1024 * 1024;

		struct scan_state
		{
			// Shadow of the CB_COLORn_* context registers, mirroring what the hardware
			// would hold, so a target split across several packets still adds up.
			uint32_t regs[kNumSlots][kNumHwRegs] = {};
			uint32_t written[kNumSlots]          = {}; // bit k set once m_regs[k] has been seen

			sce::Gnm::RenderTarget largest{};
			uint64_t               largestArea = 0;
			bool                   hasLargest  = false;

			// Slot 0 as of the most recent draw. Overwritten every time, so once the
			// scan finishes it holds the final pass's target.
			sce::Gnm::RenderTarget last{};
			bool                   hasLast = false;

			uint64_t dwordsScanned = 0;

			// Shadow of the depth registers, indexed by k_db_* below, and where to
			// record the depth buffers draws use (null: not looking).
			uint32_t    db[16]    = {};
			uint32_t    dbWritten = 0;
			depth_list* depths    = nullptr;

			// Diagnostics, reported once if a submit yields nothing.
			uint32_t numPackets       = 0;
			uint32_t numSetContextReg = 0;
			uint32_t numCbColorWrites = 0;
			uint32_t numDraws         = 0;
			uint32_t numChains        = 0;
		};

		// Reconstructs a RenderTarget from one slot's captured registers. Width/height
		// aren't real hardware registers, so they're derived from the pitch/slice
		// registers instead (this yields the tiled/padded surface dimensions, which for
		// a driver that doesn't pad render targets is the same as the logical size).
		bool try_build_render_target(const uint32_t* regs, sce::Gnm::RenderTarget& out)
		{
			memset(&out, 0, sizeof(out));
			memcpy(out.m_regs, regs, kNumHwRegs * sizeof(uint32_t));

			if (out.getBaseAddress() == nullptr)
				return false;

			uint32_t width = out.getPitch();
			if (width == 0)
				return false;

			uint32_t sliceSizeInElements = (out.getSliceSizeDiv64Minus1() + 1) * 64;

			// A coherent target's slice size is an exact multiple of its pitch. If it
			// isn't, the shadow currently holds registers from two different binds.
			if (sliceSizeInElements % width != 0)
				return false;

			uint32_t height = sliceSizeInElements / width;
			if (height == 0)
				return false;

			// The slice covers whole tiles, so a tiled target's height comes out padded: a
			// 1920x1080 display buffer reads as 1920x1152 (1080 rounded up to 128 rows: the
			// tile height). Used as the target's size, that puts the overlay's viewport,
			// ImGui's screen and the effect chain 72 rows past the bottom of the picture, and
			// centres everything 36 rows low. Display buffers are 16:9, so when the height is
			// no more than one tile row of padding over the 16:9 height (a multiple of 64 that
			// 16:9 is not), use the 16:9 height. 1080p (1152), 720p (768), 900p (1024) and
			// 2160p (2176) all come out right; a target that is not 16:9 (a shadow map, 16:10
			// padded to 1280) is left as derived.
			const uint32_t wide = width * 9 / 16;
			if (width % 16 == 0 && wide < height && height - wide < 128 && height % 64 == 0 && wide % 64 != 0)
				height = wide;

			out.m_regs[sce::Gnm::RenderTarget::kCbWidthHeight] = (width & 0xFFFF) | ((height & 0xFFFF) << 16);

			// Whoever draws into a discovered target draws after the game has finished
			// with it, typically into the buffer about to be scanned out, which the game
			// has already decompressed. Drawing with the game's compression (CMASK fast
			// clear, FMASK, DCC) left on would write compressed tiles that nobody
			// decompresses again, and the display shows them as garbage. These registers
			// used to be missed by a register-count bug, which hid this; with them read
			// correctly, they have to be switched off here.
			out.setCmaskFastClearEnable(false);
			out.setFmaskCompressionEnable(false);
			out.setDccCompressionEnable(false);
			return true;
		}

		void evaluate_slots(scan_state& st)
		{
			for (uint32_t slot = 0; slot < kNumSlots; slot++)
			{
				if ((st.written[slot] & kMinRequiredMask) != kMinRequiredMask)
					continue;

				sce::Gnm::RenderTarget candidate;
				if (!try_build_render_target(st.regs[slot], candidate))
					continue;

				uint64_t area = uint64_t(candidate.getWidth()) * candidate.getHeight();
				if (area > st.largestArea)
				{
					st.largestArea = area;
					st.largest     = candidate;
					st.hasLargest  = true;
				}

				if (slot == 0)
				{
					st.last    = candidate;
					st.hasLast = true;
				}
			}
		}

		// The depth registers worth shadowing, as context register offsets, and their
		// index in scan_state::db.
		// Viewport 0 (PA_CL_VPORT_XSCALE..YOFFSET, 0xA10F..0xA112, as on every GCN part; not in
		// the public headers) rides along: a scene rendered at a dynamic resolution into the
		// corner of a full-size depth buffer says where with the viewport it draws with.
		//
		// The first 12 are in sce::Gnm::DepthRenderTarget::m_regs order (kDbZInfo..kDbDepthInfo),
		// so a buffer's snapshot can be handed to Gnm as a DepthRenderTarget as is.
		enum
		{
			k_db_z_info, k_db_stencil_info, k_db_z_read_base, k_db_stencil_read_base,
			k_db_z_write_base, k_db_stencil_write_base, k_db_depth_size, k_db_depth_slice,
			k_db_depth_view, k_db_htile_data_base, k_db_htile_surface, k_db_depth_info,
			k_vp_xscale, k_vp_xoffset, k_vp_yscale, k_vp_yoffset,
			k_db_count_tracked
		};
		static_assert(k_db_depth_info + 1 == depth_target::kNumRegs, "depth_target::regs must hold the DepthRenderTarget registers");

		constexpr uint32_t kDbRegs[k_db_count_tracked] =
		{
			mmDB_Z_INFO - kContextRegBase,
			mmDB_STENCIL_INFO - kContextRegBase,
			mmDB_Z_READ_BASE - kContextRegBase,
			mmDB_STENCIL_READ_BASE - kContextRegBase,
			mmDB_Z_WRITE_BASE - kContextRegBase,
			mmDB_STENCIL_WRITE_BASE - kContextRegBase,
			mmDB_DEPTH_SIZE - kContextRegBase,
			mmDB_DEPTH_SLICE - kContextRegBase,
			mmDB_DEPTH_VIEW - kContextRegBase,
			mmDB_HTILE_DATA_BASE - kContextRegBase,
			mmDB_HTILE_SURFACE - kContextRegBase,
			mmDB_DEPTH_INFO - kContextRegBase,
			0x10F, 0x110, 0x111, 0x112,
		};
		constexpr uint32_t kVpAll = (1u << k_vp_xscale) | (1u << k_vp_xoffset) | (1u << k_vp_yscale) | (1u << k_vp_yoffset);

		float as_float(uint32_t bits)
		{
			float f;
			memcpy(&f, &bits, sizeof(f));
			return f;
		}

		// The viewport the current draw renders with, if all of it has been seen, into the
		// depth buffer's tally.
		void note_viewport(const scan_state& st, depth_target& t)
		{
			if ((st.dbWritten & kVpAll) != kVpAll)
				return;

			const float xs = fabsf(as_float(st.db[k_vp_xscale]));
			const float ys = fabsf(as_float(st.db[k_vp_yscale]));

			depth_target::viewport v;
			v.w = 2.0f * xs;
			v.h = 2.0f * ys;
			v.x = as_float(st.db[k_vp_xoffset]) - xs;
			v.y = as_float(st.db[k_vp_yoffset]) - ys;
			v.draws = 1;

			if (!(v.w >= 1.0f && v.h >= 1.0f && v.w <= 16384.0f && v.h <= 16384.0f))
				return;

			t.add_viewport(v);
		}
		constexpr uint32_t kDbRequired = (1u << k_db_z_info) | (1u << k_db_z_read_base) | (1u << k_db_depth_size);

		void apply_depth_regs(scan_state& st, uint32_t startReg, uint32_t numData, const uint32_t* values)
		{
			for (uint32_t i = 0; i < k_db_count_tracked; i++)
			{
				if (kDbRegs[i] >= startReg && kDbRegs[i] < startReg + numData)
				{
					st.db[i] = values[kDbRegs[i] - startReg];
					st.dbWritten |= 1u << i;
					if (st.depths)
						st.depths->db_writes++;
				}
			}
		}

		// At a draw: the depth buffer it renders with, if any, into the list.
		void record_depth(scan_state& st)
		{
			if (!st.depths)
				return;

			st.depths->draws++;
			st.depths->seen_mask |= st.dbWritten;

			if ((st.dbWritten & kDbRequired) != kDbRequired)
			{
				st.depths->incomplete++;
				return;
			}

			const uint32_t zinfo  = st.db[k_db_z_info];
			const uint32_t format = (zinfo & GNM_DB_Z_INFO__FORMAT__MASK) >> GNM_DB_Z_INFO__FORMAT__SHIFT;
			const uint64_t base   = uint64_t(st.db[k_db_z_read_base]) << 8;
			if (format == 0 || base == 0)
				return;   // depth disabled for this draw

			st.depths->depth_draws++;

			depth_list& list = *st.depths;
			for (uint32_t i = 0; i < list.count; i++)
			{
				if (list.items[i].address == base)
				{
					list.items[i].draws++;
					note_viewport(st, list.items[i]);
					return;
				}
			}

			if (list.count >= depth_list::kMax)
				return;

			const uint32_t size   = st.db[k_db_depth_size];
			const uint32_t pitch  = (((size & GNM_DB_DEPTH_SIZE__PITCH_TILE_MAX__MASK) >> GNM_DB_DEPTH_SIZE__PITCH_TILE_MAX__SHIFT) + 1) * 8;
			const uint32_t height = (((size & GNM_DB_DEPTH_SIZE__HEIGHT_TILE_MAX__MASK) >> GNM_DB_DEPTH_SIZE__HEIGHT_TILE_MAX__SHIFT) + 1) * 8;
			const bool     sliced = (st.dbWritten & (1u << k_db_depth_slice)) != 0;
			const uint64_t tiles  = sliced
				? uint64_t((st.db[k_db_depth_slice] & GNM_DB_DEPTH_SLICE__SLICE_TILE_MAX__MASK) >> GNM_DB_DEPTH_SLICE__SLICE_TILE_MAX__SHIFT) + 1
				: (uint64_t(pitch) * height) / 64;   // not seen in this submit: take the size as given

			// A bind's slice (in 8x8 tiles) covers at least its pitch x height; tiled
			// layouts pad it further, so it is often larger. Smaller means the shadow holds
			// registers from two different binds (setDepthRenderTarget writes them in more
			// than one packet) and this size is not this buffer's: reading it as that size
			// would run off its end.
			if (tiles * 64 < uint64_t(pitch) * height)
			{
				list.rejected++;
				return;
			}

			depth_target& t = list.items[list.count++];
			t.address   = base;
			t.pitch     = pitch;
			t.height    = height;
			t.slice_pixels = tiles * 64;
			t.format    = format;
			t.tile_mode = (zinfo & GNM_DB_Z_INFO__TILE_MODE_INDEX__MASK) >> GNM_DB_Z_INFO__TILE_MODE_INDEX__SHIFT;
			t.samples   = (zinfo & GNM_DB_Z_INFO__NUM_SAMPLES__MASK) >> GNM_DB_Z_INFO__NUM_SAMPLES__SHIFT;
			t.htile     = (zinfo & GNM_DB_Z_INFO__TILE_SURFACE_ENABLE__MASK) != 0;
			t.htile_tc  = (st.dbWritten & (1u << k_db_htile_surface)) &&
			              (st.db[k_db_htile_surface] & GNM_DB_HTILE_SURFACE__TC_COMPATIBLE__MASK) != 0;
			t.draws     = 1;
			for (uint32_t r = 0; r < depth_target::kNumRegs; r++)
				t.regs[r] = st.db[r];
			t.regs_written = st.dbWritten & ((1u << depth_target::kNumRegs) - 1);
			note_viewport(st, t);
		}

		// Folds one IT_SET_CONTEXT_REG packet into the register shadow. The packet's
		// range is intersected against each slot's block rather than being required to
		// start exactly at CB_COLORn_BASE, so any split or superset range still lands.
		void apply_set_context_reg(scan_state& st, const uint32_t* body, uint32_t pktCount)
		{
			st.numSetContextReg++;

			// The header's count is the body length minus one; the body is the register
			// offset and then the values, so there are exactly `count` values. (count - 1,
			// as this once read, dropped every packet's last register: DB_DEPTH_SLICE at
			// the end of the 0xA010..0xA017 write, and single-register packets entirely.)
			uint32_t startReg = body[0] & 0xFFFF;
			uint32_t numData  = pktCount;

			if (st.depths)
				apply_depth_regs(st, startReg, numData, body + 1);

			for (uint32_t slot = 0; slot < kNumSlots; slot++)
			{
				uint32_t slotStart = kCbColorBaseReg + slot * kRegsPerSlot;
				uint32_t slotEnd   = slotStart + kNumHwRegs;

				uint32_t from = std::max(startReg, slotStart);
				uint32_t to   = std::min(startReg + numData, slotEnd);
				if (from >= to)
					continue;

				st.numCbColorWrites++;

				for (uint32_t reg = from; reg < to; reg++)
				{
					uint32_t k = reg - slotStart;

					st.regs[slot][k] = body[1 + (reg - startReg)];
					st.written[slot] |= (1u << k);
				}
			}
		}

		void scan_buffer(const uint32_t* dw, uint32_t numDwords, scan_state& st, uint32_t depth);

		// IT_INDIRECT_BUFFER body: base_lo, base_hi, then size-in-dwords plus flags.
		// Gnmx splits a frame's command buffer into segments and chains them with this,
		// so for many games the registers we're after are not in the buffer that was
		// handed to the submit call at all.
		void follow_indirect_buffer(scan_state& st, const uint32_t* body, uint32_t depth)
		{
			if (depth >= kMaxChainDepth)
				return;

			uint64_t base     = uint64_t(body[0] & ~0x3u) | (uint64_t(body[1] & 0xFFFF) << 32);
			uint32_t ibDwords = body[2] & 0xFFFFF;

			if (!base || !ibDwords || ibDwords > kMaxIbDwords)
				return;

			st.numChains++;
			scan_buffer(reinterpret_cast<const uint32_t*>(base), ibDwords, st, depth + 1);
		}

		void scan_buffer(const uint32_t* dw, uint32_t numDwords, scan_state& st, uint32_t depth)
		{
			if (!dw)
				return;

			uint32_t idx = 0;

			while (idx < numDwords)
			{
				if (st.dwordsScanned++ > kScanBudget)
					return;

				uint32_t header = dw[idx];
				uint32_t type   = (header >> 30) & 0x3;

				// Type 2 is a single-dword filler NOP; type 0 is a legacy register write
				// that GCN doesn't emit, but skip it by its length rather than walking
				// into its body as if that were more headers.
				if (type == 0)
				{
					idx += ((header >> 16) & 0x3FFF) + 2;
					continue;
				}

				if (type != 3)
				{
					idx++;
					continue;
				}

				uint32_t opcode       = (header >> 8) & 0xFF;
				uint32_t pktCount     = (header >> 16) & 0x3FFF;
				uint32_t packetDwords = pktCount + 2;

				if (idx + packetDwords > numDwords)
					break; // malformed/truncated stream — stop scanning this buffer

				st.numPackets++;

				const uint32_t* body = &dw[idx + 1];

				if (opcode == kOpSetContextReg && pktCount >= 1)
				{
					apply_set_context_reg(st, body, pktCount);
				}
				else if ((opcode == kOpIndirectBuffer || opcode == kOpIndirectBufferConst) && pktCount >= 2)
				{
					follow_indirect_buffer(st, body, depth);
				}
				else if (is_draw_opcode(opcode))
				{
					st.numDraws++;
					evaluate_slots(st);
					record_depth(st);
				}

				idx += packetDwords;
			}
		}
	}

	bool find_render_targets(void* const dcbGpuAddrs[], const uint32_t dcbSizesInBytes[], uint32_t count, scan_result& out)
	{
		scan_state st;

		for (uint32_t i = 0; i < count; i++)
		{
			if (!dcbGpuAddrs[i] || dcbSizesInBytes[i] < 8)
				continue;

			scan_buffer(reinterpret_cast<const uint32_t*>(dcbGpuAddrs[i]), dcbSizesInBytes[i] / sizeof(uint32_t), st, 0);
		}

		// A submit can bind targets without drawing into them here, so fall back to
		// whatever the shadow ended up holding.
		if (!st.hasLargest)
			evaluate_slots(st);

		if (!st.hasLargest)
		{
			// Reported once rather than every submit: the counters say which stage came
			// up empty - no packets at all means the buffer is not PM4 where we expected
			// it, packets but no CB_COLOR writes means this submit carries no rendering
			// (a flip-only command buffer looks exactly like that), and CB_COLOR writes
			// with no draws means the bind never got used here.
			static bool logged_failure = false;
			if (!logged_failure)
			{
				logged_failure = true;
				LOG_WARNING("pm4: no render target found (%u dcbs, %u packets, %u set-context-reg, %u cb_color writes, %u draws, %u chains)\n",
					count, st.numPackets, st.numSetContextReg, st.numCbColorWrites, st.numDraws, st.numChains);
			}

			return false;
		}

		out.largest     = st.largest;
		out.has_largest = st.hasLargest;
		out.last        = st.last;
		out.has_last    = st.hasLast;

		return true;
	}

	void find_depth_targets(void* const dcbGpuAddrs[], const uint32_t dcbSizesInBytes[], uint32_t count, depth_list& inout)
	{
		scan_state st;
		st.depths    = &inout;
		memcpy(st.db, inout.carry, sizeof(st.db));
		st.dbWritten = inout.carry_written;

		for (uint32_t i = 0; i < count; i++)
		{
			if (!dcbGpuAddrs[i] || dcbSizesInBytes[i] < 8)
				continue;

			scan_buffer(reinterpret_cast<const uint32_t*>(dcbGpuAddrs[i]), dcbSizesInBytes[i] / sizeof(uint32_t), st, 0);
		}

		memcpy(inout.carry, st.db, sizeof(st.db));
		inout.carry_written = st.dbWritten;
	}

	bool find_largest_render_target(void* const dcbGpuAddrs[], const uint32_t dcbSizesInBytes[], uint32_t count, sce::Gnm::RenderTarget& outTarget)
	{
		scan_result result;
		if (!find_render_targets(dcbGpuAddrs, dcbSizesInBytes, count, result))
			return false;

		outTarget = result.largest;
		return true;
	}
}
