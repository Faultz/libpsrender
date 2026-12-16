#pragma once

// debug_overlay — the platform-neutral part of the "Render Info" debug window.
//
// The framerate / frame-time / fps / frame-index block (and the frame-time bookkeeping it
// mutates) was identical between both backends. The caller owns the surrounding
// ImGui::Begin/End and appends its own platform-specific target info after this.

#include "render_context_base.h" // debug_context_base

namespace psrender::debug_overlay
{
	// Emits the shared perf Text lines and advances ctx.last_frame_time. No Begin/End.
	void draw_perf(debug_context_base& ctx, int frame_index);
}
