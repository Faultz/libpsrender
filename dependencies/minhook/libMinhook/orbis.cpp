#include <scebase_common.h>

#include "orbis.h"

// See the matching note in hook.cpp's EnumerateThreads(): 0x0058248 is a
// PS4-libkernel-build-specific offset, not re-derived for Prospero. Both functions are
// currently unused by anything in this repo (nothing in liborbisutil/liborbisrender
// calls GetByName/GetById), so they're stubbed out rather than gated to a no-op that
// would look like it did something — a caller added later should notice these return
// nullptr on Prospero rather than get a plausible-looking wrong thread.
#if _SCE_TARGET_OS_ORBIS

#include <string.h>

uintptr_t GetLibkernelBase()
{
	SceKernelModuleInfo info;
	memset(&info, 0, sizeof(info));
	info.size = sizeof(info);
	if (sceKernelGetModuleInfo(kLibkernelHandle, &info) != 0)
		return 0;
	return reinterpret_cast<uintptr_t>(info.segmentInfo[0].address);
}

thread** GetThreadListHead()
{
	static bool      searched = false;
	static thread**  head     = nullptr;
	if (searched)
		return head;
	searched = true;

	// pthread_resume_all_np, in both libkernel.sprx and libkernel_sys.sprx (9.00 checked):
	//   lea rax, [rip + head]   48 8D 05 <rel32>
	//   mov rbx, [rax]          48 8B 18
	// shortly after its prologue.
	void* fn = nullptr;
	if (sceKernelDlsym(kLibkernelHandle, "pthread_resume_all_np", &fn) != 0 || !fn)
	{
		printf("minhook: pthread_resume_all_np not found; threads are not frozen while hooking\n");
		return nullptr;
	}

	const uint8_t* p = static_cast<const uint8_t*>(fn);
	for (int i = 0; i < 0x80; i++)
	{
		if (p[i] == 0x48 && p[i + 1] == 0x8D && p[i + 2] == 0x05 && p[i + 7] == 0x48 && p[i + 8] == 0x8B && p[i + 9] == 0x18)
		{
			int32_t rel;
			memcpy(&rel, p + i + 3, 4);
			head = reinterpret_cast<thread**>(const_cast<uint8_t*>(p + i + 7) + rel);
			return head;
		}
	}

	printf("minhook: thread list not found in pthread_resume_all_np; threads are not frozen while hooking\n");
	return nullptr;
}

thread* GetByName(const char* name)
{
	thread** list = GetThreadListHead();
	if (!list)
		return nullptr;

	auto currentThread = *list;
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
	thread** list = GetThreadListHead();
	if (!list)
		return nullptr;
	auto currentThread = *list;
	while (currentThread != nullptr)
	{
		if (currentThread->tid == id)
			return currentThread;
		currentThread = currentThread->next;
	}
	return nullptr;
}

#elif _SCE_TARGET_OS_PROSPERO

// Unchanged from before for Prospero: by name, and no thread list (see EnumerateThreads).
uintptr_t GetLibkernelBase()
{
	return GetModuleAddress<uintptr_t>("libkernel.sprx");
}

thread** GetThreadListHead()
{
	return nullptr;
}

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