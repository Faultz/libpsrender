#pragma once

#include <stdint.h>

// Runtime binding of the libSceGnmDriver C API (ORBIS), the Gnm twin of agc_dispatch.
//
// libSceGnm.a / libSceGnmx.a (DrawCommandBuffer, LightweightGfxContext, ...) bottom out in C
// entry points imported from libSceGnmDriver: sceGnmDrawIndex, sceGnmSetVsShader,
// sceGnmDrawInitDefaultHardwareState350, sceGnmSubmitCommandBuffers, ... A game always has
// libSceGnmDriver(.sprx or ForNeoMode) loaded. GnmCompositor does not: it only loads
// libSceGnmDriver_sys, which exports 59 functions (submits, eq events, the sys calls) and none
// of the command builders. Linked the usual way, every builder import would stay unresolved
// there and the first DrawCommandBuffer call would crash. Loading libSceGnmDriver.sprx into
// the compositor is not an option: its module_start opens the GPU device and reprograms
// global state (GS ring sizes, tessellation ring, memory regions).
//
// So, as for Agc, libpsrender defines each entry point itself (gnm_dispatch.cpp, one hidden
// thunk per name in gnm_imports.inc) and resolves it at runtime from the driver module that is
// already loaded. With libSceGnmDriver_sys, a name it does not export binds to the local port
// in gnm_fallback.cpp: the stateless builders (verified byte for byte against the 9.008.031
// base and Neo drivers, see tools/gnm_fallback_check.py) and the constant queries. Stateful
// calls that have no port (submitDone, compute queues, mip stats, embedded shaders, the
// indirect draws, Hs shaders) trap with their name in the log if anything calls them.
//
// init() is called first thing in render_context::create(); a thunk reached before that
// resolves lazily through the same path.
namespace gnm_dispatch
{
	enum class provider
	{
		none,
		game, // libSceGnmDriver / libSceGnmDriverForNeoMode (+ _padebug)
		sys,  // libSceGnmDriver_sys (+ _padebug): GnmCompositor and other system processes
	};

	// Idempotent and thread-safe. Returns false if no driver module is loaded.
	bool init();

	provider get_provider();

	inline bool is_sys() { return get_provider() == provider::sys; }

	// Name of the bound driver module ("libSceGnmDriver_sys", ...), or "" if none.
	const char* module_name();

	// Address of an export of the bound driver module, or 0. For hooks: these are the real
	// driver functions, never our thunks or ports.
	uintptr_t driver_export(const char* name);

	// Re-reads base/Neo mode for the ports (sys provider only). GnmCompositor re-reads
	// sceKernelIsNeoMode() itself after a mode change event, so the ports follow it per frame.
	void refresh_mode();

	// Entry points bound to a local port (sys provider only) and entry points with nothing
	// behind them at all (these trap if called).
	uint32_t ported_count();
	uint32_t missing_count();
}
