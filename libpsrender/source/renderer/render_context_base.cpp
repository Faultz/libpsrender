#include "render_context_base.h"

#include <kernel.h>
#include <sys/dmem.h>

#if _SCE_TARGET_OS_ORBIS
#include "utils/texture.h"
#endif

// Last resort for a pool: flexible memory mapped with GPU access. A game typically allocates all
// the direct memory it is shown, so without a loader hiding some from it (Fusion does) there is
// none left for us; flexible memory usually has room, and the kernel allows GPU access to it
// (probed on hardware: CPU rw + GPU rw mappings succeed, protection 0x33). It is cached memory, so
// GPU access is slower than garlic, which is fine for an overlay.
//
// The pools are capped well below the direct-memory sizes: the game needs its flexible memory too
// (38 MB free in the game measured), so this takes at most `cap` and leaves `headroom` untouched.
static psutil::memory::direct_memory_allocator* flexible_pool(size_t wanted, size_t cap, const char* name)
{
	constexpr size_t headroom = 8u << 20;

	size_t available = 0;
	sceKernelAvailableFlexibleMemorySize(&available);

	size_t size = wanted < cap ? wanted : cap;
	if (available < headroom + (1u << 20))
	{
		LOG_ERROR("%s: only %zu KB of flexible memory free; not taking any\n", name, available >> 10);
		return nullptr;
	}
	if (size > available - headroom)
		size = available - headroom;
	size &= ~static_cast<size_t>(0xFFFF);   // 64 KB granularity

	auto* pool = new psutil::memory::direct_memory_allocator();
	pool->initialize_flexible(size, name);
	if (!pool->initialised)
	{
		delete pool;
		return nullptr;
	}

	LOG_WARNING("%s: no direct memory for the renderer; using %zu KB of GPU-visible flexible memory (%zu KB were free)\n",
		name, size >> 10, available >> 10);
	return pool;
}

bool render_context_base::create_allocators(size_t garlic_size, size_t onion_size)
{
#if _SCE_TARGET_OS_ORBIS
	const SceKernelMemoryType garlic_type = SCE_KERNEL_WC_GARLIC;
	const SceKernelMemoryType onion_type = SCE_KERNEL_WB_ONION;
#elif _SCE_TARGET_OS_PROSPERO
	const SceKernelMemoryType garlic_type = SCE_KERNEL_MTYPE_C;
	const SceKernelMemoryType onion_type = SCE_KERNEL_MTYPE_C_SHARED;
#endif

#if _SCE_TARGET_OS_ORBIS
	if (force_flexible_pools)
	{
		LOG_WARNING("renderer pools: force_flexible_pools set, not using direct memory\n");
		garlic_memory_allocator = flexible_pool(garlic_size, 8u << 20, "render context garlic");
		onion_memory_allocator  = flexible_pool(onion_size, 16u << 20, "render context onion");
		return garlic_memory_allocator && onion_memory_allocator;
	}
#endif

	garlic_memory_allocator = new psutil::memory::direct_memory_allocator(garlic_size, garlic_type, "render context garlic", SCE_KERNEL_MAIN_DMEM_SIZE + 500_MB);
	if (!garlic_memory_allocator->initialised)
	{
		auto buffer = psutil::resolve::get_module_address<off_t*>("direct-memory-plugin.sprx", "garlic_address");
		if (buffer)
		{
			garlic_memory_allocator = new psutil::memory::direct_memory_allocator(reinterpret_cast<void*>(*buffer), garlic_size, garlic_type, "render context garlic");
			if (garlic_memory_allocator->initialised)
			{
				LOG_DEBUG("using existing garlic allocator from address\n");
			}
		}

#if _SCE_TARGET_OS_ORBIS
		if (!garlic_memory_allocator->initialised)
		{
			if (auto* flex = flexible_pool(garlic_size, 8u << 20, "render context garlic"))
				garlic_memory_allocator = flex;
		}
#endif

		if (!garlic_memory_allocator->initialised)
			return false;
	}

	onion_memory_allocator = new psutil::memory::direct_memory_allocator(onion_size, onion_type, "render context onion", SCE_KERNEL_MAIN_DMEM_SIZE + 500_MB);
	if (!onion_memory_allocator->initialised)
	{
		auto buffer = psutil::resolve::get_module_address<off_t*>("direct-memory-plugin.sprx", "onion_address");
		if (buffer)
		{
			onion_memory_allocator = new psutil::memory::direct_memory_allocator(reinterpret_cast<void*>(*buffer), onion_size, onion_type, "render context onion");
			if (onion_memory_allocator->initialised)
			{
				LOG_DEBUG("using existing onion allocator from address\n");
			}
		}

#if _SCE_TARGET_OS_ORBIS
		if (!onion_memory_allocator->initialised)
		{
			if (auto* flex = flexible_pool(onion_size, 16u << 20, "render context onion"))
				onion_memory_allocator = flex;
		}
#endif

		if (!onion_memory_allocator->initialised)
			return false;
	}

	return true;
}

bool render_context_base::wait_for_hooks(uint32_t timeout_us)
{
	const uint64_t start = sceKernelGetProcessTime();
	while (s_hooks_in_flight.load() != 0)
	{
		if (sceKernelGetProcessTime() - start > timeout_us)
			return false;
		sceKernelUsleep(1000);
	}
	return true;
}

void render_context_base::release_allocators()
{
#if _SCE_TARGET_OS_ORBIS
	// Textures still alive past this point must not free into the pool going away.
	if (texture::allocator == garlic_memory_allocator)
		texture::allocator = nullptr;
#endif

	if (garlic_memory_allocator)
	{
		delete garlic_memory_allocator;
		garlic_memory_allocator = nullptr;
		LOG_DEBUG("garlic memory allocator released\n");
	}

	if (onion_memory_allocator)
	{
		delete onion_memory_allocator;
		onion_memory_allocator = nullptr;
		LOG_DEBUG("onion memory allocator released\n");
	}
}
