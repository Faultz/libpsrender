#include "imgui_layer.h"

#include "render_context_base.h"

#ifdef __ORBIS__
#include "imgui/backend/imgui_impl_orbis.h"
#include "imgui/backend/imgui_impl_gnm.h"
#else
#include "imgui/backend/imgui_impl_prospero.h"
#include "imgui/backend/imgui_impl_agc.h"
#endif

namespace
{
	// ImGui allocations go through the render context's onion (CPU-write/GPU-read) pool —
	// the same pool both backends already used via their own copies of these callbacks.
	psutil::memory::direct_memory_allocator* onion()
	{
		auto* backend = render_context_base::active();
		return backend ? backend->get_onion_allocator() : nullptr;
	}

	void* imgui_alloc(size_t size, void* /*user*/)
	{
		auto allocator = onion();
		return allocator ? allocator->allocate(size, 8, "") : nullptr;
	}

	void imgui_free(void* ptr, void* /*user*/)
	{
		auto allocator = onion();
		if (allocator)
			allocator->free(ptr);
	}
}

namespace psrender::imgui_layer
{
	void init(std::function<void(ImGuiIO&)> load_fonts_cb)
	{
		ImGui::SetAllocatorFunctions(imgui_alloc, imgui_free, nullptr);

		ImGui::CreateContext();

#ifdef __ORBIS__
		ImGui_ImplOrbis_Init();
		ImGui_ImplGnm_Init(load_fonts_cb);
#else
		ImGui_ImplProspero_Init();
		ImGui_ImplAgc_Init(load_fonts_cb);
#endif
	}

	void new_frame()
	{
#ifdef __ORBIS__
		ImGui_ImplOrbis_NewFrame();
		ImGui_ImplGnm_NewFrame();
#else
		ImGui_ImplProspero_NewFrame();
		ImGui_ImplAgc_NewFrame();
#endif
		ImGui::NewFrame();
	}

	void shutdown()
	{
#ifdef __ORBIS__
		ImGui_ImplGnm_Shutdown();
		ImGui_ImplOrbis_Shutdown();
#else
		ImGui_ImplAgc_Shutdown();
		ImGui_ImplProspero_Shutdown();
#endif
		ImGui::DestroyContext();
	}
}
