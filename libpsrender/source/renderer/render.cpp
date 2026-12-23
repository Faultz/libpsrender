#include "render.h"

#include <memory>

// Phase 3: renderer owns the concrete backend instance (selected at compile time) as a
// unique_ptr and drives it through the render_context_base virtual interface.

namespace psrender
{
	namespace
	{
		std::unique_ptr<platform_context> g_backend;
	}

	renderer& renderer::get()
	{
		static renderer instance;
		return instance;
	}

	bool renderer::init(const config& cfg)
	{
		if (!g_backend)
			g_backend = std::make_unique<platform_context>();

		return g_backend->create(cfg.features, cfg.on_frame, cfg.on_load_fonts);
	}

	void renderer::shutdown()
	{
		if (!g_backend)
			return;

		g_backend->release();
		g_backend.reset();
	}

	bool renderer::begin_frame(int flip_index)
	{
		return g_backend && g_backend->begin_frame(flip_index);
	}

	void renderer::update_frame()
	{
		if (g_backend)
			g_backend->update_frame();
	}

	void renderer::end_frame()
	{
		if (g_backend)
			g_backend->end_frame();
	}

#ifndef __ORBIS__
	void renderer::set_scanout_buffers(int32_t bufferIndexStart, const SceVideoOutBuffers* buffers, int32_t bufferNum, const SceVideoOutBufferAttribute2* attribute)
	{
		if (g_backend && buffers && attribute && bufferNum > 0)
			g_backend->on_register_buffers(0, bufferIndexStart, buffers, bufferNum, attribute, 0);
	}
#endif

	bool renderer::is_running() const
	{
		return g_backend && g_backend->is_initialized();
	}

	bool renderer::display_size(uint32_t& out_width, uint32_t& out_height) const
	{
		return g_backend && g_backend->get_display_size(out_width, out_height);
	}

	psutil::memory::direct_memory_allocator* renderer::garlic_allocator() const
	{
		return g_backend ? g_backend->get_garlic_allocator() : nullptr;
	}

	psutil::memory::direct_memory_allocator* renderer::onion_allocator() const
	{
		return g_backend ? g_backend->get_onion_allocator() : nullptr;
	}

	texture renderer::create_texture(const std::string& path, bool use_cache)
	{
#ifdef __ORBIS__
		return g_backend ? g_backend->create_texture(path, use_cache) : texture();
#else
		// render_context_agc has no texture registry yet; construct directly.
		(void)use_cache;
		return texture(path);
#endif
	}

	platform_context* renderer::backend()
	{
		return g_backend.get();
	}
}
