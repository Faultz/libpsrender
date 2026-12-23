#include "gnm_dispatch.h"
#include "gnm_fallback.h"

#include <libpsutil.h>

#include <kernel.h>
#include <string.h>
#include <strings.h>

#include <atomic>
#include <mutex>

extern "C" int ioctl(int fd, unsigned long request, ...);

// ---------------------------------------------------------------------------------------
// Slots: one resolved target pointer per libSceGnmDriver entry point.
// ---------------------------------------------------------------------------------------
#define GNM_IMPORT(name) extern "C" __attribute__((visibility("hidden"), used)) void* orbisrender_gnm_ptr_##name = nullptr;
#include "gnm_imports.inc"
#undef GNM_IMPORT

namespace
{
	struct import_entry
	{
		const char* name;
		void** slot;
	};

	const import_entry k_imports[] =
	{
#define GNM_IMPORT(name) { #name, &orbisrender_gnm_ptr_##name },
#include "gnm_imports.inc"
#undef GNM_IMPORT
	};

	// What libSceGnmDriver_sys lacks and gnm_fallback.cpp provides.
	struct port_entry
	{
		const char* name;
		void* fn;
	};

#define PORT(name) { #name, (void*)gnmfb_##name }
#define PORT_AS(name, fn) { #name, (void*)gnmfb_##fn }
	const port_entry k_ports[] =
	{
		PORT(sceGnmDrawIndex),
		PORT(sceGnmDrawIndexAuto),
		PORT(sceGnmDrawIndexOffset),
		PORT(sceGnmDrawOpaqueAuto),
		PORT(sceGnmDispatchDirect),
		PORT(sceGnmDispatchIndirect),
		PORT(sceGnmDispatchIndirectOnMec),
		PORT(sceGnmDispatchInitDefaultHardwareState),
		PORT(sceGnmDrawInitDefaultHardwareState350),
		PORT(sceGnmDrawInitToDefaultContextState400),
		PORT(sceGnmResetVgtControl),
		PORT(sceGnmSetVgtControl),
		PORT(sceGnmSetVsShader),
		PORT(sceGnmUpdateVsShader),
		PORT(sceGnmSetPsShader350),
		PORT(sceGnmUpdatePsShader350),
		PORT(sceGnmSetCsShaderWithModifier),
		PORT(sceGnmSetEsShader),
		PORT(sceGnmSetLsShader),
		PORT(sceGnmSetGsShader),
		PORT(sceGnmUpdateGsShader),
		PORT(sceGnmComputeWaitOnAddress),
		PORT(sceGnmComputeWaitSemaphore),
		PORT(sceGnmInsertPushMarker),
		PORT(sceGnmInsertSetMarker),
		PORT(sceGnmInsertPushColorMarker),
		PORT(sceGnmInsertSetColorMarker),
		PORT(sceGnmInsertPopMarker),
		PORT(sceGnmInsertDingDongMarker),
		PORT(sceGnmBeginWorkload),
		PORT(sceGnmEndWorkload),
		PORT(sceGnmCreateWorkloadStream),
		PORT(sceGnmDestroyWorkloadStream),
		PORT(sceGnmAreSubmitsAllowed),
		PORT(sceGnmDriverTriggerCapture),
		PORT(sceRazorCaptureImmediate),
		PORT(sceGnmGetOffChipTessellationBufferSize),
		PORT(sceGnmGetTheTessellationFactorRingBufferBaseAddress),
		PORT(sceGnmLogicalCuMaskToPhysicalCuMask),
		PORT_AS(sceGnmDriverCaptureInProgress, return_zero),
		PORT_AS(sceGnmDriverTraceInProgress, return_zero),
		PORT_AS(sceGnmGetGpuBlockStatus, return_zero),
		PORT_AS(sceGnmGetGpuInfoStatus, return_zero),
		PORT_AS(sceGnmGetLastWaitedAddress, return_zero),
		PORT_AS(sceGnmGetProtectionFaultTimeStamp, return_zero),
		PORT_AS(sceGnmGetShaderProgramBaseAddress, return_zero),
		PORT_AS(sceGnmGetShaderStatus, return_zero),
		PORT_AS(sceRazorIsLoaded, return_zero),
		PORT_AS(sceGnmFindResourcesPublic, return_not_enabled),
		PORT_AS(sceGnmGetOwnerName, return_not_enabled),
		PORT_AS(sceGnmGetResourceBaseAddressAndSizeInBytes, return_not_enabled),
		PORT_AS(sceGnmGetResourceName, return_not_enabled),
		PORT_AS(sceGnmGetResourceShaderGuid, return_not_enabled),
		PORT_AS(sceGnmGetResourceType, return_not_enabled),
		PORT_AS(sceGnmGetResourceUserData, return_not_enabled),
		PORT_AS(sceGnmQueryResourceRegistrationUserMemoryRequirements, return_not_enabled),
		PORT_AS(sceGnmRegisterGdsResource, return_not_enabled),
		PORT_AS(sceGnmRegisterOwner, return_not_enabled),
		PORT_AS(sceGnmRegisterResource, return_not_enabled),
		PORT_AS(sceGnmSetResourceRegistrationUserMemory, return_not_enabled),
		PORT_AS(sceGnmSetResourceUserData, return_not_enabled),
		PORT_AS(sceGnmUnregisterAllResourcesForOwner, return_not_enabled),
		PORT_AS(sceGnmUnregisterOwnerAndResources, return_not_enabled),
		PORT_AS(sceGnmUnregisterResource, return_not_enabled),
	};
#undef PORT
#undef PORT_AS

	// Module names as sceKernelGetModuleInfo reports them, most specific first.
	struct provider_module
	{
		const char* name;
		gnm_dispatch::provider kind;
	};

	const provider_module k_modules[] =
	{
		{ "libSceGnmDriverForNeoMode",         gnm_dispatch::provider::game },
		{ "libSceGnmDriver_padebugForNeoMode", gnm_dispatch::provider::game },
		{ "libSceGnmDriver",                   gnm_dispatch::provider::game },
		{ "libSceGnmDriver_padebug",           gnm_dispatch::provider::game },
		{ "libSceGnmDriver_sys",               gnm_dispatch::provider::sys },
		{ "libSceGnmDriver_sys_padebug",       gnm_dispatch::provider::sys },
	};

	std::mutex             g_init_mutex;
	std::atomic<bool>      g_initialized{ false };
	gnm_dispatch::provider g_provider = gnm_dispatch::provider::none;
	const char*            g_module   = "";
	int                    g_handle   = -1;
	uint32_t               g_ported   = 0;
	uint32_t               g_missing  = 0;

	// Compared without the extension, so "libSceGnmDriver" and "libSceGnmDriver.sprx" match
	// and "libSceGnmDriver_sys" does not.
	bool module_name_is(const char* reported, const char* base)
	{
		const size_t n = strlen(base);
		if (strncasecmp(reported, base, n) != 0)
			return false;
		return reported[n] == '\0' || reported[n] == '.';
	}

	// Name of module `handle` with any directory stripped, or false if it is not a module.
	bool module_name(int handle, char (&out)[256])
	{
		SceKernelModuleInfo info;
		memset(&info, 0, sizeof(info));
		info.size = sizeof(info);
		if (sceKernelGetModuleInfo(handle, &info) < 0)
			return false;
		info.name[sizeof(info.name) - 1] = '\0';
		const char* base = strrchr(info.name, '/');
		strncpy(out, base ? base + 1 : info.name, sizeof(out) - 1);
		out[sizeof(out) - 1] = '\0';
		return true;
	}

	bool exports(int handle, const char* name)
	{
		void* address = nullptr;
		return sceKernelDlsym(handle, name, &address) >= 0 && address;
	}

	// Classifies one module: a Gnm driver exports sceGnmSubmitCommandBuffers; the game driver
	// also exports the command builders, libSceGnmDriver_sys does not. Our own thunks are hidden,
	// so this module never matches.
	bool try_driver(int handle)
	{
		if (!exports(handle, "sceGnmSubmitCommandBuffers"))
			return false;

		const bool game = exports(handle, "sceGnmDrawIndex");
		char name[256] = {};
		module_name(handle, name);

		g_handle   = handle;
		g_provider = game ? gnm_dispatch::provider::game : gnm_dispatch::provider::sys;
		g_module   = game ? "libSceGnmDriver" : "libSceGnmDriver_sys";
		for (const provider_module& m : k_modules)
		{
			if (module_name_is(name, m.name))
			{
				g_module = m.name;
				break;
			}
		}

		LOG_INFO("gnm_dispatch: driver is module 0x%x \"%s\" (%s)\n", handle, name, game ? "game driver" : "system driver");
		return true;
	}

	// Finds the loaded driver module without loading anything. By what it exports rather than by
	// name, so path prefixes, suffixes or variants (_padebug, ForNeoMode) in the reported name do
	// not matter. If the module list cannot be read, module handles are probed directly (they are
	// small integers; libkernel is always 0x2001).
	bool find_driver()
	{
		int handles[512];
		size_t count = 0;
		const int list = sceKernelGetModuleList(handles, sizeof(handles) / sizeof(handles[0]), &count);
		if (list >= 0)
		{
			if (count > sizeof(handles) / sizeof(handles[0]))
				count = sizeof(handles) / sizeof(handles[0]);
			for (size_t i = 0; i < count; i++)
				if (try_driver(handles[i]))
					return true;
		}

		// In GnmCompositor sceKernelGetModuleList reports only the main executable (handle 0), none
		// of the system libraries. So probe handles directly; libkernel is always 0x2001, and the
		// other libraries' handles are in the same small ranges.
		LOG_WARNING("gnm_dispatch: module list (%d entries, 0x%08X) has no Gnm driver; probing module handles\n", list >= 0 ? (int)count : -1, list < 0 ? list : 0);
		int probed = 0;
		for (int h = 0; h < 0x10000; h++)
		{
			char name[256];
			if (!module_name(h, name))
				continue;
			probed++;
			if (try_driver(h))
				return true;
		}

		// Nothing matched: say what is loaded, so the driver can be identified from the log.
		LOG_ERROR("gnm_dispatch: no module exports sceGnmSubmitCommandBuffers; %d module handle(s) found:\n", probed);
		for (int h = 0; h < 0x10000; h++)
		{
			char name[256];
			if (module_name(h, name))
				LOG_ERROR("gnm_dispatch:   0x%x %s\n", h, name);
		}
		return false;
	}

	void* port_for(const char* name)
	{
		for (const port_entry& p : k_ports)
			if (strcmp(p.name, name) == 0)
				return p.fn;
		return nullptr;
	}

	// The Neo driver's module_start reads one GPU capability bit (ioctl 0xC0108120 on the gc
	// device) that picks between two encodings of the VGT control packet. Read it the same way.
	bool g_neo_flag_read = false;

	void init_port_mode()
	{
		gnmfb_neo = sceKernelIsNeoMode() ? 1 : 0;
		if (!gnmfb_neo || g_neo_flag_read)
			return;
		g_neo_flag_read = true;

		const int fd = sceKernelOpen("/dev/gc", SCE_KERNEL_O_RDWR, 0);
		if (fd < 0)
		{
			LOG_WARNING("gnm_dispatch: cannot open /dev/gc (0x%08X); assuming the Neo VGT capability bit is clear\n", fd);
			return;
		}

		uint32_t query[4] = {};
		if (ioctl(fd, 0xC0108120ul, query) == 0)
			gnmfb_neo_flag = query[0] != 0 ? 1 : 0;
		sceKernelClose(fd);
	}

	void resolve_all()
	{
		g_ported  = 0;
		g_missing = 0;

		if (g_provider == gnm_dispatch::provider::sys)
			init_port_mode();

		for (const auto& entry : k_imports)
		{
			void* address = nullptr;
			if (sceKernelDlsym(g_handle, entry.name, &address) >= 0 && address)
			{
				*entry.slot = address;
				continue;
			}

			if (g_provider == gnm_dispatch::provider::sys)
			{
				if (void* fn = port_for(entry.name))
				{
					*entry.slot = fn;
					g_ported++;
					continue;
				}
			}

			g_missing++;
			LOG_WARNING("gnm_dispatch: %s exports no %s and there is no port; it traps if called\n", g_module, entry.name);
		}
	}
}

namespace gnm_dispatch
{
	bool init()
	{
		if (g_initialized.load(std::memory_order_acquire))
			return g_provider != provider::none;

		std::lock_guard<std::mutex> lock(g_init_mutex);
		if (g_initialized.load(std::memory_order_relaxed))
			return g_provider != provider::none;

		// Never load a driver here: in a system process that would start libSceGnmDriver next to
		// libSceGnmDriver_sys, which is exactly what this file exists to avoid.
		find_driver();

		if (g_provider == provider::none)
		{
			LOG_ERROR("gnm_dispatch: no Gnm driver module is loaded\n");
		}
		else
		{
			resolve_all();
			const uint32_t total = (uint32_t)(sizeof(k_imports) / sizeof(k_imports[0]));
			LOG_INFO("gnm_dispatch: %s: %u/%u entry points exported, %u ported%s, %u missing\n", g_module,
				total - g_ported - g_missing, total, g_ported,
				g_provider == provider::sys ? (gnmfb_neo ? (gnmfb_neo_flag ? " (Neo, VGT bit set)" : " (Neo)") : " (base)") : "", g_missing);
		}

		g_initialized.store(true, std::memory_order_release);
		return g_provider != provider::none;
	}

	provider get_provider()
	{
		init();
		return g_provider;
	}

	const char* module_name()
	{
		init();
		return g_module;
	}

	uintptr_t driver_export(const char* name)
	{
		if (!init())
			return 0;
		void* address = nullptr;
		if (sceKernelDlsym(g_handle, name, &address) < 0)
			return 0;
		return reinterpret_cast<uintptr_t>(address);
	}

	void refresh_mode()
	{
		if (g_provider == provider::sys)
			init_port_mode();
	}

	uint32_t ported_count()
	{
		init();
		return g_ported;
	}

	uint32_t missing_count()
	{
		init();
		return g_missing;
	}
}

// Slow path of every thunk: the slot was still null. Resolve (once), then hand back the
// target, or trap with the name so an entry point with nothing behind it is obvious in the log.
extern "C" __attribute__((visibility("hidden"), used)) void* orbisrender_gnm_resolve_slot(void** slot)
{
	gnm_dispatch::init();

	if (*slot)
		return *slot;

	for (const auto& entry : k_imports)
	{
		if (entry.slot == slot)
		{
			LOG_ERROR("gnm_dispatch: %s called but %s does not export it and there is no port\n", entry.name, g_module);
			break;
		}
	}

	__builtin_trap();
}

// ---------------------------------------------------------------------------------------
// Thunks: identical to agc_dispatch's (see there for the register save/restore reasoning).
// ---------------------------------------------------------------------------------------
asm(R"(
	.text
	.p2align 4
	.hidden orbisrender_gnm_slow
	.type orbisrender_gnm_slow,@function
orbisrender_gnm_slow:
	pushq  %rbp
	movq   %rsp, %rbp
	subq   $0xC0, %rsp
	movq   %rdi, 0x00(%rsp)
	movq   %rsi, 0x08(%rsp)
	movq   %rdx, 0x10(%rsp)
	movq   %rcx, 0x18(%rsp)
	movq   %r8,  0x20(%rsp)
	movq   %r9,  0x28(%rsp)
	movdqu %xmm0, 0x40(%rsp)
	movdqu %xmm1, 0x50(%rsp)
	movdqu %xmm2, 0x60(%rsp)
	movdqu %xmm3, 0x70(%rsp)
	movdqu %xmm4, 0x80(%rsp)
	movdqu %xmm5, 0x90(%rsp)
	movdqu %xmm6, 0xA0(%rsp)
	movdqu %xmm7, 0xB0(%rsp)
	movq   %rax, %rdi
	call   orbisrender_gnm_resolve_slot
	movq   %rax, %r11
	movq   0x00(%rsp), %rdi
	movq   0x08(%rsp), %rsi
	movq   0x10(%rsp), %rdx
	movq   0x18(%rsp), %rcx
	movq   0x20(%rsp), %r8
	movq   0x28(%rsp), %r9
	movdqu 0x40(%rsp), %xmm0
	movdqu 0x50(%rsp), %xmm1
	movdqu 0x60(%rsp), %xmm2
	movdqu 0x70(%rsp), %xmm3
	movdqu 0x80(%rsp), %xmm4
	movdqu 0x90(%rsp), %xmm5
	movdqu 0xA0(%rsp), %xmm6
	movdqu 0xB0(%rsp), %xmm7
	movq   %rbp, %rsp
	popq   %rbp
	jmpq   *%r11
	.size orbisrender_gnm_slow, .-orbisrender_gnm_slow
)");

#define GNM_IMPORT(name)                                              \
	asm("\t.text\n"                                                   \
	    "\t.p2align 4\n"                                              \
	    "\t.globl " #name "\n"                                        \
	    "\t.hidden " #name "\n"                                       \
	    "\t.type " #name ",@function\n"                               \
	    #name ":\n"                                                   \
	    "\tmovq orbisrender_gnm_ptr_" #name "(%rip), %rax\n"          \
	    "\ttestq %rax, %rax\n"                                        \
	    "\tjz 1f\n"                                                   \
	    "\tjmpq *%rax\n"                                              \
	    "1:\n"                                                        \
	    "\tleaq orbisrender_gnm_ptr_" #name "(%rip), %rax\n"          \
	    "\tjmp orbisrender_gnm_slow\n"                                \
	    "\t.size " #name ", .-" #name "\n");
#include "gnm_imports.inc"
#undef GNM_IMPORT
