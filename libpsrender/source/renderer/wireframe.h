#pragma once

// wireframe — runtime wireframe overlay for GNM draw calls.
//
// Hooks every sceGnmDraw* entry point and, for draws that pass the filter, switches the
// game's own PA_SU_SC_MODE_CNTL write before the draw to wireframe polygon mode (see
// hooks/sce_gnm_wireframe.cpp). Filtered by index count range and per-frame draw index
// range, all tuneable from ImGui at runtime.

#include <cstdint>
#include <atomic>

namespace psrender::wireframe
{
	struct filter
	{
		int min_index_count = 64;
		int max_index_count = 500000;
		int first_draw      = 0;
		int last_draw       = 10000;
	};

	// Global state — accessed from the static hook thunks (no instance context).
	inline std::atomic<bool> enabled{ false };
	inline filter            current_filter{};
	inline std::atomic<int>  draw_counter{ 0 };

	// Set while this thread is recording our own overlay (the flip hooks set it around the user
	// callback). Our ImGui and post-processing draws go through the same sceGnmDraw* entry points
	// as the game's, and must neither be wireframed nor disturb the game's draw tracking.
	inline thread_local bool in_overlay = false;

	// Reset the per-frame draw counter. Call once per flip.
	inline void reset_frame() { draw_counter.store(0, std::memory_order_relaxed); }

	// Returns true if the current draw should be wireframed.
	inline bool should_wireframe(int index_count)
	{
		if (!enabled.load(std::memory_order_relaxed))
			return false;

		int draw_index = draw_counter.fetch_add(1, std::memory_order_relaxed);

		auto& f = current_filter;
		if (draw_index < f.first_draw || draw_index > f.last_draw)
			return false;
		if (index_count < f.min_index_count || index_count > f.max_index_count)
			return false;

		return true;
	}

	// Write a SET_CONTEXT_REG PM4 packet for PA_SU_SC_MODE_CNTL at cmdBuffer,
	// forcing wireframe polygon mode. Returns the number of dwords written (3).
	// Caller must ensure at least 3 dwords of space remain.
	inline uint32_t write_wireframe_pm4(uint32_t* cmdBuffer)
	{
		// PM4 type-3 header: IT_SET_CONTEXT_REG (0x69), length = 1 body dword
		// Header format: [31:30]=3 (type3), [15:8]=opcode, [29:16]=count-1
		constexpr uint32_t IT_SET_CONTEXT_REG = 0x69;
		constexpr uint32_t header = (3u << 30) | (1u << 16) | (IT_SET_CONTEXT_REG << 8);

		// PA_SU_SC_MODE_CNTL is context register 0xA205; SET_CONTEXT_REG offsets
		// from 0xA000, so the offset dword is 0x205.
		constexpr uint32_t PA_SU_SC_MODE_CNTL_OFFSET = 0x205;

		// Register value (the encoding PrimitiveSetup::setPolygonMode() uses):
		//   [4:3]  POLY_MODE            = 1 (dual polygon mode)
		//   [7:5]  POLYMODE_FRONT_PTYPE = 1 (lines)
		//   [10:8] POLYMODE_BACK_PTYPE  = 1 (lines)
		//   [2:0]  cull / face          = 0 (no culling, so backfaces are visible)
		constexpr uint32_t value = (1u << 3) | (1u << 5) | (1u << 8);

		cmdBuffer[0] = header;
		cmdBuffer[1] = PA_SU_SC_MODE_CNTL_OFFSET;
		cmdBuffer[2] = value;

		return 3;
	}

	// Draw the ImGui wireframe controls. Call from update_frame() inside a window.
	void draw_ui();
}
