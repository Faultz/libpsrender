#pragma once

#include <stdio.h>
#include <stdint.h>
#include <string>
#include <KernelExt.h>

template<typename T = uintptr_t>
T GetAbsoluteAddress(uintptr_t address, uintptr_t base = -1)
{
	return reinterpret_cast<T>((base == -1 ? 0x400000 : base) + address);
}

template<typename T = uintptr_t>
T GetRelativeAddress(uintptr_t address, uintptr_t base)
{
	return reinterpret_cast<T>(address - base);
}

template<typename T = uintptr_t>
T GetModuleAddress(std::string module)
{
	int library = sceKernelLoadStartModule(module.data(), 0, nullptr, 0, nullptr, nullptr);
	if (library > 0)
	{
		SceKernelModuleInfo moduleInfo;
		moduleInfo.size = sizeof(SceKernelModuleInfo);
		if (sceKernelGetModuleInfo(library, &moduleInfo) == 0)
		{
			return reinterpret_cast<T>(moduleInfo.segmentInfo[0].address);
		}
	}

	return {};
}	

template<typename T = uintptr_t>
T GetExport(int handle, std::string function)
{
	uint64_t libraryFunctionAddr;
	if (sceKernelDlsym(handle, function.data(), (void**)&libraryFunctionAddr) == 0)
	{
		return (T)libraryFunctionAddr;
	}
	else
		return 0;
}

thread* GetByName(const char* name);
thread* GetById(uint32_t id);

// libkernel is always module handle 0x2001 (8193), whichever variant the process has:
// libkernel.sprx in games, libkernel_sys.sprx in system processes (GnmCompositor, ...).
constexpr int kLibkernelHandle = 0x2001;

// Base of libkernel's text segment, or 0.
uintptr_t GetLibkernelBase();

// libkernel's list of pthreads (the head pthread_suspend_all_np / pthread_resume_all_np walk,
// linked through thread::next). Found from pthread_resume_all_np's code rather than a fixed
// offset, so it works for libkernel and libkernel_sys and across firmware. Null if the code
// does not have the expected shape; callers then treat the process as having no other threads.
thread** GetThreadListHead();

#include <Defs/KernelExtDefs.h>