#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <kernel.h>

#ifdef __ORBIS__
#include <gnm.h>
#include <gnmx.h>
#else
#include <agc.h>
#endif

#include <libpsutil.h>

// Public API: psrender::renderer + config + feature bits + the platform texture
// alias. render.h pulls in the platform context and texture types for the current build.
#include "../source/renderer/render.h"

// Backend headers callers may still touch directly (ImGui backends for input/font wiring,
// and the platform shader/texture types).
#ifdef __ORBIS__
#include "../source/renderer/imgui/backend/imgui_impl_orbis.h"
#include "../source/renderer/imgui/backend/imgui_impl_gnm.h"

#include "../source/renderer/utils/texture.h"
#include "../source/renderer/utils/shaders.h"
#else
#include "../source/renderer/imgui/backend/imgui_impl_prospero.h"
#include "../source/renderer/imgui/backend/imgui_impl_agc.h"

#include "../source/renderer/utils/texture_agc.h"
#include "../source/renderer/utils/shaders_agc.h"
#endif

// SDK libraries (Gnm/Agc, VideoOut, PngDec, ...) are linked by the libpsrender objects that
// use them; libpsutil.h links libpsutil, fmt, minhook and the kernel stubs.
#pragma comment(lib, "libpsrender.a")
