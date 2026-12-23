// Native companion to gnm_fallback_check.py for the builders Unicorn cannot run (they use
// AVX moves). Loads a driver's CODE segment dump into executable memory at its own layout,
// calls the driver functions directly through the SysV ABI, and compares with the ports.
// Only success paths are exercised: error paths go through fwrite's PLT, which is not bound.
//
//   g++ -O1 -o native_check.exe gnm_fallback_native_check.cpp ../source/renderer/gnm/gnm_fallback.cpp
//   native_check.exe <code.bin> <neo 0|1> <name>=<hex offset> ...

#include "../source/renderer/gnm/gnm_fallback.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

typedef uint64_t (__attribute__((sysv_abi)) *sysv_fn)(uint64_t, uint64_t, uint64_t, uint64_t);

static const uint32_t kFill = 0xCDCDCDCD;
static const size_t kDwords = 1100;

int main(int argc, char** argv)
{
	if (argc < 4)
		return 2;

	FILE* f = fopen(argv[1], "rb");
	if (!f)
		return 2;
	std::vector<uint8_t> code;
	uint8_t chunk[4096];
	size_t n;
	while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
		code.insert(code.end(), chunk, chunk + n);
	fclose(f);

	const int neo = atoi(argv[2]);
	std::map<std::string, uint64_t> fn;
	for (int i = 3; i < argc; i++)
	{
		const char* eq = strchr(argv[i], '=');
		fn[std::string(argv[i], static_cast<size_t>(eq - argv[i]))] = strtoull(eq + 1, nullptr, 16);
	}

	uint8_t* image = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x40000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	memcpy(image, code.data(), code.size());

	static uint32_t drv[kDwords], port[kDwords];
	uint32_t regs[16];
	for (int i = 0; i < 16; i++)
		regs[i] = 0x9E3779B9u * (i + 1);
	regs[1] = 0;

	int failures = 0, total = 0;
	for (int flag = 0; flag <= (neo ? 1 : 0); flag++)
	{
		image[0x100B0] = static_cast<uint8_t>(flag);
		gnmfb_neo      = neo;
		gnmfb_neo_flag = flag;

		struct test { const char* name; uint64_t a1; uint64_t a2; };
		const test tests[] = {
			{ "sceGnmDrawInitDefaultHardwareState350", 0xFF, 0 },
			{ "sceGnmDrawInitDefaultHardwareState350", 0x100, 0 },
			{ "sceGnmDrawInitDefaultHardwareState350", 0x200, 0 },
			{ "sceGnmDrawInitToDefaultContextState400", 0x100, 0 },
			{ "sceGnmDrawInitToDefaultContextState400", 0x101, 0 },
			{ "sceGnmDispatchInitDefaultHardwareState", 0x100, 0 },
			{ "sceGnmDispatchInitDefaultHardwareState", 0x80, 0 },
			{ "sceGnmSetPsShader350", 0x28, (uint64_t)regs },
			{ "sceGnmSetPsShader350", 0x28, 0 },
			{ "sceGnmSetPsShader350", 0x27, (uint64_t)regs },
			{ "sceGnmUpdatePsShader350", 0x28, (uint64_t)regs },
			{ "sceGnmUpdatePsShader350", 0x28, 0 },
		};

		for (const test& t : tests)
		{
			total++;
			for (size_t i = 0; i < kDwords; i++)
				drv[i] = port[i] = kFill;

			const uint64_t d = reinterpret_cast<sysv_fn>(image + fn.at(t.name))((uint64_t)drv, t.a1, t.a2, 0);
			uint64_t p = 0;
			const std::string name = t.name;
			if (name == "sceGnmDrawInitDefaultHardwareState350")       p = gnmfb_sceGnmDrawInitDefaultHardwareState350(port, (uint32_t)t.a1);
			else if (name == "sceGnmDrawInitToDefaultContextState400") p = gnmfb_sceGnmDrawInitToDefaultContextState400(port, (uint32_t)t.a1);
			else if (name == "sceGnmDispatchInitDefaultHardwareState") p = gnmfb_sceGnmDispatchInitDefaultHardwareState(port, (uint32_t)t.a1);
			else if (name == "sceGnmSetPsShader350")                   p = (uint32_t)gnmfb_sceGnmSetPsShader350(port, (uint32_t)t.a1, (const uint32_t*)t.a2);
			else if (name == "sceGnmUpdatePsShader350")                p = (uint32_t)gnmfb_sceGnmUpdatePsShader350(port, (uint32_t)t.a1, (const uint32_t*)t.a2);

			const bool same_ret = (uint32_t)d == (uint32_t)p;
			const bool same_buf = memcmp(drv, port, sizeof(drv)) == 0;
			if (!same_ret || !same_buf)
			{
				failures++;
				size_t first = 0;
				while (first < kDwords && drv[first] == port[first])
					first++;
				printf("MISMATCH neo=%d flag=%d %s(%llx, %llx): ret %llx vs %llx, first diff dword %zu: %08X vs %08X\n", neo, flag, t.name,
					(unsigned long long)t.a1, (unsigned long long)t.a2, (unsigned long long)(uint32_t)d, (unsigned long long)(uint32_t)p,
					first, first < kDwords ? drv[first] : 0, first < kDwords ? port[first] : 0);
			}
		}
	}

	printf("native: %d cases, %d mismatches\n", total, failures);
	return failures ? 1 : 0;
}
