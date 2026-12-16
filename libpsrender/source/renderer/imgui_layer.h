#pragma once

// imgui_layer — the ImGui context lifecycle shared by both render backends.
//
// The create/shutdown/new-frame sequences were byte-for-byte identical between
// render_context (Gnm) and render_context_agc (Agc) apart from which platform (input) and
// renderer (draw) ImGui backend functions they called. Those calls are selected at compile
// time inside imgui_layer.cpp, so each context just calls these three functions.
//
// The per-frame draw submission (ImGui_Impl*_RenderDrawData) stays in each context because
// it takes the platform command-buffer type (LightweightGfxContext* vs DrawCommandBuffer*).

#include <functional>

#include "imgui/imgui.h"

namespace psrender::imgui_layer
{
	// SetAllocatorFunctions (onion-backed) + CreateContext + platform Init + renderer Init.
	void init(std::function<void(ImGuiIO&)> load_fonts_cb);

	// platform NewFrame + renderer NewFrame + ImGui::NewFrame.
	void new_frame();

	// renderer Shutdown + platform Shutdown + DestroyContext.
	void shutdown();
}
