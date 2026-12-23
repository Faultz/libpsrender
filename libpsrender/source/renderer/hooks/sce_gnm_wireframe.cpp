#include "../render_context.h"
#include "../wireframe.h"
#include "../render.h"

// Hook thunks for sceGnmDraw* entry points. When wireframe is enabled and the current draw passes
// the filter, the thunk finds the SET_CONTEXT_REG that set PA_SU_SC_MODE_CNTL since this thread's
// previous draw and switches its polygon mode to lines, in place, before the draw is written.
//
// Packets are only ever parsed FORWARD from a known boundary. Every draw starts on a packet
// boundary (the driver writes the draw packet at cmdBuffer) and ends on one (cmdBuffer +
// numDwords), so the span between one draw's end and the next draw's start is a run of real
// packets that can be walked header by header with no guessing. An earlier version scanned
// backwards dword by dword and "validated" what it found; that accepted data embedded in the
// command buffer (Gnmx puts descriptors and constants inside NOP packets) as a packet header, and
// patching it corrupted the stream: "GPU Bad packet error: Reserved bit", GPU_FAULT_BAD_COMMAND_ASYNC.

using namespace psrender;

static constexpr uint32_t kOpSetContextReg       = 0x69;
static constexpr uint32_t kPaSuScModeCntlOffset  = 0x205; // PA_SU_SC_MODE_CNTL - 0xA000

// PA_SU_SC_MODE_CNTL, as sce::Gnm::PrimitiveSetup::setPolygonMode() encodes it (read from
// libSceGnm's regs.cpp: it clears bits 3..10, then sets POLY_MODE = 1 if either side is not fill):
//   [4:3]  POLY_MODE             1 = dual (per-face) polygon mode; 2 and 3 are not valid
//   [7:5]  POLYMODE_FRONT_PTYPE  0 = points, 1 = lines, 2 = triangles
//   [10:8] POLYMODE_BACK_PTYPE   same
static constexpr uint32_t kPolyModeMask = (3u << 3) | (7u << 5) | (7u << 8);
static constexpr uint32_t kPolyModeWire = (1u << 3) | (1u << 5) | (1u << 8);

static_assert(kPolyModeMask == 0x7F8 && kPolyModeWire == 0x128, "PA_SU_SC_MODE_CNTL polygon mode encoding");

// Longest span between two draws that is walked. Anything longer is most likely a command buffer
// switch, not a run of state packets, and is skipped.
static constexpr uint32_t kMaxSpanDwords = 8192;

// Where the last draw this thread recorded ended: a known packet boundary in the command buffer
// it is building. Null until the thread's first draw, or after one we could not follow.
static thread_local uint32_t* t_last_draw_end = nullptr;

// True if [a, b) lies in one CPU-readable-and-writable mapping. Cached per thread: a game records
// thousands of draws a frame from a handful of command buffers, so this is one kernel query per
// buffer rather than per draw.
static bool same_mapping(const uint32_t* a, const uint32_t* b)
{
	thread_local uintptr_t lo = 0, hi = 0;

	const uintptr_t pa = reinterpret_cast<uintptr_t>(a);
	const uintptr_t pb = reinterpret_cast<uintptr_t>(b);

	if (!(pb > lo && pb <= hi))
	{
		void* start = nullptr;
		void* end   = nullptr;
		int   prot  = 0;
		constexpr int rw = SCE_KERNEL_PROT_CPU_READ | SCE_KERNEL_PROT_CPU_WRITE;

		if (sceKernelQueryMemoryProtection(const_cast<uint32_t*>(b - 1), &start, &end, &prot) != SCE_OK || (prot & rw) != rw)
		{
			lo = hi = 0;
			return false;
		}

		lo = reinterpret_cast<uintptr_t>(start);
		hi = reinterpret_cast<uintptr_t>(end);
	}

	return pa >= lo && pb <= hi;
}

// Walks the packets in [from, to). Returns the value slot of the last SET_CONTEXT_REG that writes
// PA_SU_SC_MODE_CNTL, or null if there is none or the span does not parse as packets landing
// exactly on `to` (then nothing is touched).
static uint32_t* find_mode_cntl(uint32_t* from, uint32_t* to)
{
	uint32_t* found = nullptr;
	uint32_t* p = from;

	while (p < to)
	{
		const uint32_t h = *p;

		// Gnm only writes type-3 packets into a DCB (plus, at most, the canonical type-2 filler).
		// Anything else means this is not the packet stream we think it is.
		if (h == 0x80000000u)
		{
			p += 1;
			continue;
		}
		if ((h >> 30) != 3)
			return nullptr;

		const uint32_t count = (h >> 16) & 0x3FFF;
		uint32_t* next = p + count + 2;
		if (next > to)
			return nullptr;

		if (((h >> 8) & 0xFF) == kOpSetContextReg && count >= 1)
		{
			const uint32_t start = p[1] & 0xFFFF;
			if (kPaSuScModeCntlOffset >= start && kPaSuScModeCntlOffset < start + count)
				found = &p[2 + (kPaSuScModeCntlOffset - start)];
		}

		p = next;
	}

	return p == to ? found : nullptr;
}

static bool logged_wireframe_miss = false;

// Before the driver writes a draw at `cmd`. `observed_count` is what the draw observer is told:
// the real index count, or 0 when it lives in GPU memory.
static void before_draw(uint32_t* cmd, int index_count, uint32_t observed_count)
{
	// Our own overlay (ImGui, orbishade) draws through the same entry points; leave it alone.
	if (wireframe::in_overlay)
		return;

	if (draw_observer observer = on_game_draw.load(std::memory_order_acquire))
		observer(cmd, observed_count);

	if (!wireframe::should_wireframe(index_count))
		return;

	uint32_t* last = t_last_draw_end;
	if (!last || last > cmd || static_cast<uint32_t>(cmd - last) > kMaxSpanDwords || !same_mapping(last, cmd))
		return;   // first draw in this buffer, or the thread switched buffers: nothing safe to walk

	if (uint32_t* value = find_mode_cntl(last, cmd))
	{
		*value = (*value & ~kPolyModeMask) | kPolyModeWire;
	}
	else if (!logged_wireframe_miss)
	{
		logged_wireframe_miss = true;
		LOG_INFO("wireframe: a draw had no PA_SU_SC_MODE_CNTL write since the previous one; it keeps the current mode\n");
	}
}

// After the driver wrote a `num_dwords` draw at `cmd`. Only a successful write moves the boundary:
// on failure libSceGnm does not advance its write pointer either.
static void after_draw(uint32_t* cmd, uint32_t num_dwords, int result)
{
	if (wireframe::in_overlay)
		return;

	t_last_draw_end = result == 0 ? cmd + num_dwords : nullptr;

	if (draw_done_observer observer = on_game_draw_done.load(std::memory_order_acquire))
		observer(cmd, num_dwords, result);
}

// ---------------------------------------------------------------------------
// sceGnmDrawIndex(cmd, 10, indexCount, indexAddr, predAndMod, inlineMode)
// ---------------------------------------------------------------------------
static int sceGnmDrawIndex_h(uint32_t* cmdBuffer, uint32_t numDwords,
	uint32_t indexCount, const void* indexAddr, uint32_t predAndMod, uint32_t inlineMode)
{
	render_context_base::hook_guard guard;
	auto& det = render_context::instance_for_hooks()->wireframe_detours.drawIndex;

	before_draw(cmdBuffer, static_cast<int>(indexCount), indexCount);
	const int res = det.invoke<int>(cmdBuffer, numDwords, indexCount, indexAddr, predAndMod, inlineMode);
	after_draw(cmdBuffer, numDwords, res);
	return res;
}

// ---------------------------------------------------------------------------
// sceGnmDrawIndexAuto(cmd, 7, indexCount, predAndMod)
// ---------------------------------------------------------------------------
static int sceGnmDrawIndexAuto_h(uint32_t* cmdBuffer, uint32_t numDwords,
	uint32_t indexCount, uint32_t pred)
{
	render_context_base::hook_guard guard;
	auto& det = render_context::instance_for_hooks()->wireframe_detours.drawIndexAuto;

	before_draw(cmdBuffer, static_cast<int>(indexCount), indexCount);
	const int res = det.invoke<int>(cmdBuffer, numDwords, indexCount, pred);
	after_draw(cmdBuffer, numDwords, res);
	return res;
}

// ---------------------------------------------------------------------------
// sceGnmDrawIndexIndirect(cmd, 9, dataOffset, stage, vertexOffsetSgpr, instanceOffsetSgpr, pred)
// ---------------------------------------------------------------------------
static int sceGnmDrawIndexIndirect_h(uint32_t* cmdBuffer, uint32_t numDwords,
	uint32_t dataOffsetInBytes, uint32_t stage,
	uint8_t vertexOffsetUserSgpr, uint8_t instanceOffsetUserSgpr, uint32_t pred)
{
	render_context_base::hook_guard guard;
	auto& det = render_context::instance_for_hooks()->wireframe_detours.drawIndexIndirect;

	// The index count lives in GPU memory; treat the draw as passing the count filter.
	before_draw(cmdBuffer, wireframe::current_filter.min_index_count, 0);
	const int res = det.invoke<int>(cmdBuffer, numDwords, dataOffsetInBytes, stage, vertexOffsetUserSgpr, instanceOffsetUserSgpr, pred);
	after_draw(cmdBuffer, numDwords, res);
	return res;
}

// ---------------------------------------------------------------------------
// sceGnmDrawOpaqueAuto(cmd, 7, predAndMod). Three arguments: declaring two, as an earlier version
// did, forwarded whatever the thunk left in edx as the draw modifier.
// ---------------------------------------------------------------------------
static int sceGnmDrawOpaqueAuto_h(uint32_t* cmdBuffer, uint32_t numDwords, uint32_t predAndMod)
{
	render_context_base::hook_guard guard;
	auto& det = render_context::instance_for_hooks()->wireframe_detours.drawOpaqueAuto;

	before_draw(cmdBuffer, wireframe::current_filter.min_index_count, 0);
	const int res = det.invoke<int>(cmdBuffer, numDwords, predAndMod);
	after_draw(cmdBuffer, numDwords, res);
	return res;
}

// ---------------------------------------------------------------------------
// sceGnmDrawIndexOffset(cmd, 9, indexOffset, indexCount, predAndMod). Draws from the index
// buffer bound with setIndexBuffer(); the usual path for engines (UE4's RHI among them) that
// bind an index buffer once and draw ranges of it.
// ---------------------------------------------------------------------------
static int sceGnmDrawIndexOffset_h(uint32_t* cmdBuffer, uint32_t numDwords,
	uint32_t indexOffset, uint32_t indexCount, uint32_t pred)
{
	render_context_base::hook_guard guard;
	auto& det = render_context::instance_for_hooks()->wireframe_detours.drawIndexOffset;

	before_draw(cmdBuffer, static_cast<int>(indexCount), indexCount);
	const int res = det.invoke<int>(cmdBuffer, numDwords, indexOffset, indexCount, pred);
	after_draw(cmdBuffer, numDwords, res);
	return res;
}

// ---------------------------------------------------------------------------
// sceGnmDrawIndexMultiInstanced(cmd, 13, indexCount, instanceCount, indexAddr, objectIdAddr, pred)
// ---------------------------------------------------------------------------
static int sceGnmDrawIndexMultiInstanced_h(uint32_t* cmdBuffer, uint32_t numDwords,
	uint32_t indexCount, uint32_t instanceCount, const void* indexAddr, const void* objectIdAddr, uint32_t pred)
{
	render_context_base::hook_guard guard;
	auto& det = render_context::instance_for_hooks()->wireframe_detours.drawIndexMultiInstanced;

	before_draw(cmdBuffer, static_cast<int>(indexCount), indexCount);
	const int res = det.invoke<int>(cmdBuffer, numDwords, indexCount, instanceCount, indexAddr, objectIdAddr, pred);
	after_draw(cmdBuffer, numDwords, res);
	return res;
}

// ---------------------------------------------------------------------------
// sceGnmDrawIndirect(cmd, 9, dataOffset, stage, vertexOffsetSgpr, instanceOffsetSgpr, pred)
// ---------------------------------------------------------------------------
static int sceGnmDrawIndirect_h(uint32_t* cmdBuffer, uint32_t numDwords,
	uint32_t dataOffsetInBytes, uint32_t stage,
	uint8_t vertexOffsetUserSgpr, uint8_t instanceOffsetUserSgpr, uint32_t pred)
{
	render_context_base::hook_guard guard;
	auto& det = render_context::instance_for_hooks()->wireframe_detours.drawIndirect;

	before_draw(cmdBuffer, wireframe::current_filter.min_index_count, 0);
	const int res = det.invoke<int>(cmdBuffer, numDwords, dataOffsetInBytes, stage, vertexOffsetUserSgpr, instanceOffsetUserSgpr, pred);
	after_draw(cmdBuffer, numDwords, res);
	return res;
}

// ---------------------------------------------------------------------------
// sceGnmDraw[Index]IndirectCountMulti(cmd, 16, dataOffset, maxCount, countAddr, stage,
//                                     vertexOffsetSgpr, instanceOffsetSgpr, pred)
// ---------------------------------------------------------------------------
static int sceGnmDrawIndexIndirectCountMulti_h(uint32_t* cmdBuffer, uint32_t numDwords,
	uint32_t dataOffsetInBytes, uint32_t maxCount, void* countAddress, uint32_t stage,
	uint8_t vertexOffsetUserSgpr, uint8_t instanceOffsetUserSgpr, uint32_t pred)
{
	render_context_base::hook_guard guard;
	auto& det = render_context::instance_for_hooks()->wireframe_detours.drawIndexIndirectCountMulti;

	before_draw(cmdBuffer, wireframe::current_filter.min_index_count, 0);
	const int res = det.invoke<int>(cmdBuffer, numDwords, dataOffsetInBytes, maxCount, countAddress, stage, vertexOffsetUserSgpr, instanceOffsetUserSgpr, pred);
	after_draw(cmdBuffer, numDwords, res);
	return res;
}

static int sceGnmDrawIndirectCountMulti_h(uint32_t* cmdBuffer, uint32_t numDwords,
	uint32_t dataOffsetInBytes, uint32_t maxCount, void* countAddress, uint32_t stage,
	uint8_t vertexOffsetUserSgpr, uint8_t instanceOffsetUserSgpr, uint32_t pred)
{
	render_context_base::hook_guard guard;
	auto& det = render_context::instance_for_hooks()->wireframe_detours.drawIndirectCountMulti;

	before_draw(cmdBuffer, wireframe::current_filter.min_index_count, 0);
	const int res = det.invoke<int>(cmdBuffer, numDwords, dataOffsetInBytes, maxCount, countAddress, stage, vertexOffsetUserSgpr, instanceOffsetUserSgpr, pred);
	after_draw(cmdBuffer, numDwords, res);
	return res;
}

// ---------------------------------------------------------------------------
// Installation — called from render_context::create().
// ---------------------------------------------------------------------------
void render_context::install_wireframe_hooks(const char* gnm_driver_library)
{
	// A driver that lacks one of these (older firmware) just goes without that hook.
	auto install = [&](const char* name, void* thunk, psutil::hook::detour& out)
	{
		if (!detour_manager.create(name, gnm_driver_library, name, thunk))
		{
			LOG_WARNING("draw hook %s not installed\n", name);
			return;
		}
		if (psutil::hook::detour* d = detour_manager.get(name))
		{
			out = *d;
			out.enable();
		}
	};

	install("sceGnmDrawIndex",                   (void*)sceGnmDrawIndex_h,                   wireframe_detours.drawIndex);
	install("sceGnmDrawIndexAuto",               (void*)sceGnmDrawIndexAuto_h,               wireframe_detours.drawIndexAuto);
	install("sceGnmDrawIndexIndirect",           (void*)sceGnmDrawIndexIndirect_h,           wireframe_detours.drawIndexIndirect);
	install("sceGnmDrawOpaqueAuto",              (void*)sceGnmDrawOpaqueAuto_h,              wireframe_detours.drawOpaqueAuto);
	install("sceGnmDrawIndexOffset",             (void*)sceGnmDrawIndexOffset_h,             wireframe_detours.drawIndexOffset);
	install("sceGnmDrawIndexMultiInstanced",     (void*)sceGnmDrawIndexMultiInstanced_h,     wireframe_detours.drawIndexMultiInstanced);
	install("sceGnmDrawIndirect",                (void*)sceGnmDrawIndirect_h,                wireframe_detours.drawIndirect);
	install("sceGnmDrawIndexIndirectCountMulti", (void*)sceGnmDrawIndexIndirectCountMulti_h, wireframe_detours.drawIndexIndirectCountMulti);
	install("sceGnmDrawIndirectCountMulti",      (void*)sceGnmDrawIndirectCountMulti_h,      wireframe_detours.drawIndirectCountMulti);

	LOG_INFO("draw hooks installed\n");
}
