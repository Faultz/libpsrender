#pragma once

#include <libpsutil.h>
#include <video_out.h>

// Finds a title's already-registered scan-out buffers on PS5 without any per-title addresses.
//
// sceVideoOutRegisterBuffers2 is the only public way to learn them, and most titles call it long
// before an overlay PRX is loaded, so the hook never sees it. PS4 solves the same problem by
// sigscanning libSceVideoOut for its private port lookup and reading the buffer table out of it
// (render_context.cpp, LegacyVideoOut). This is the PS5 equivalent, done as a signature scan of
// memory instead of a code signature, so it doesn't depend on a particular libSceVideoOut build:
//
//   1. Anchor: a SceVideoOutBufferAttribute2. Its fields are tightly constrained (a known
//      SCE_VIDEO_OUT_PIXEL_FORMAT2_* value, tiling mode 0/1, plausible width/height, zero
//      aspect ratio), so stray matches are very unlikely, and it carries exactly what
//      Agc::Core::translate needs.
//   2. Table: a run of SceVideoOutBuffers entries ({data, metadata, 0, 0}) whose data pointers
//      are distinct, aligned, GPU-mapped, and each at least width*height*bpp long. Looked for
//      next to the anchor first, then anywhere in the same module.
//
// Searched, in order: libSceVideoOut.sprx's writable segments (VideoOut's own copy, the
// PS5 analogue of what the PS4 path reads), then the game's (eboot) writable segments.
// Only module segments are read, never arbitrary ranges.
namespace scanout_scan
{
	constexpr int32_t kMaxBuffers = 16;

	struct result
	{
		SceVideoOutBuffers buffers[kMaxBuffers] = {};
		int32_t count = 0;
		SceVideoOutBufferAttribute2 attribute = {};
		const char* source = nullptr; // module the table was found in
		uintptr_t table_address = 0;
		uintptr_t attribute_address = 0;
	};

	// One full pass. Safe to call from any thread; reads only loaded module segments.
	// `verbose` logs every candidate (and, if nothing matched, raw pixel-format hits in
	// libSceVideoOut's data so its layout can be worked out from the log).
	bool find(result& out, bool verbose);

	// Bytes per pixel of a SCE_VIDEO_OUT_PIXEL_FORMAT2_* value, or 0 if it isn't one.
	uint32_t bytes_per_pixel(uint64_t pixel_format);
}
