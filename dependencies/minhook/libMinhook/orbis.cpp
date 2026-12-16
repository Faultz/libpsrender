#include <scebase_common.h>

#include "orbis.h"

// See the matching note in hook.cpp's EnumerateThreads(): 0x0058248 is a
// PS4-libkernel-build-specific offset, not re-derived for Prospero. Both functions are
// currently unused by anything in this repo (nothing in liborbisutil/liborbisrender
// calls GetByName/GetById), so they're stubbed out rather than gated to a no-op that
// would look like it did something — a caller added later should notice these return
// nullptr on Prospero rather than get a plausible-looking wrong thread.
#if _SCE_TARGET_OS_ORBIS

thread* GetByName(const char* name)
{
	auto libkernel = GetModuleAddress<uintptr_t>("libkernel.sprx");
	if (libkernel == 0)
	{
		printf("Failed to get libkernel.sprx address\n");
		return nullptr;
	}

	auto currentThread = *reinterpret_cast<thread**>(GetAbsoluteAddress(0x0058248, libkernel));
	while (currentThread != nullptr)
	{
		char threadName[32];
		if (sceKernelGetThreadName(currentThread->tid, threadName) < 0)
		{
			return nullptr;
		}

		if (strcmp(threadName, name) == 0)
			return currentThread;

		currentThread = currentThread->next;
	}
	return nullptr;
}

thread* GetById(uint32_t id)
{
	auto libkernel = GetModuleAddress<uintptr_t>("libkernel.sprx");
	if (libkernel == 0)
	{
		printf("Failed to get libkernel.sprx address\n");
		return nullptr;
	}
	auto currentThread = *reinterpret_cast<thread**>(GetAbsoluteAddress(0x0058248, libkernel));
	while (currentThread != nullptr)
	{
		if (currentThread->tid == id)
			return currentThread;
		currentThread = currentThread->next;
	}
	return nullptr;
}

#elif _SCE_TARGET_OS_PROSPERO

thread* GetByName(const char* name)
{
	(void)name;
	return nullptr;
}

thread* GetById(uint32_t id)
{
	(void)id;
	return nullptr;
}

#endif