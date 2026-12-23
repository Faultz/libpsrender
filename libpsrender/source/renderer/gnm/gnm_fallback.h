#pragma once

#include <stdint.h>

// Local ports of libSceGnmDriver entry points that libSceGnmDriver_sys does not export.
// gnm_dispatch binds these in their place when the process only has the _sys driver.
extern "C"
{
	extern int gnmfb_neo;
	extern int gnmfb_neo_flag;

	int32_t  gnmfb_sceGnmDrawIndex(uint32_t* cmd, uint32_t num_dwords, uint32_t index_count, uint64_t index_addr, uint32_t modifier);
	int32_t  gnmfb_sceGnmDrawIndexAuto(uint32_t* cmd, uint32_t num_dwords, uint32_t index_count, uint32_t modifier);
	int32_t  gnmfb_sceGnmDrawIndexOffset(uint32_t* cmd, uint32_t num_dwords, uint32_t index_offset, uint32_t index_count, uint32_t modifier);
	int32_t  gnmfb_sceGnmDrawOpaqueAuto(uint32_t* cmd, uint32_t num_dwords, uint32_t modifier);

	int32_t  gnmfb_sceGnmDispatchDirect(uint32_t* cmd, uint32_t num_dwords, uint32_t x, uint32_t y, uint32_t z, uint32_t modifier);
	int32_t  gnmfb_sceGnmDispatchIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset, uint32_t modifier);
	int32_t  gnmfb_sceGnmDispatchIndirectOnMec(uint32_t* cmd, uint32_t num_dwords, uint64_t args, uint32_t modifier);
	uint32_t gnmfb_sceGnmDispatchInitDefaultHardwareState(uint32_t* cmd, uint32_t num_dwords);

	uint32_t gnmfb_sceGnmDrawInitDefaultHardwareState350(uint32_t* cmd, uint32_t num_dwords);
	uint32_t gnmfb_sceGnmDrawInitToDefaultContextState400(uint32_t* cmd, uint32_t num_dwords);
	int32_t  gnmfb_sceGnmResetVgtControl(uint32_t* cmd, uint32_t num_dwords);
	int32_t  gnmfb_sceGnmSetVgtControl(uint32_t* cmd, uint32_t num_dwords, uint32_t prim_group_size_minus_one, uint32_t partial_vs_wave, uint32_t wd_switch_only_on_eop);

	int32_t  gnmfb_sceGnmSetVsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, uint32_t modifier);
	int32_t  gnmfb_sceGnmUpdateVsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, uint32_t modifier);
	int32_t  gnmfb_sceGnmSetPsShader350(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs);
	int32_t  gnmfb_sceGnmUpdatePsShader350(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs);
	int32_t  gnmfb_sceGnmSetCsShaderWithModifier(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, uint32_t modifier);
	int32_t  gnmfb_sceGnmSetEsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, uint32_t modifier);
	int32_t  gnmfb_sceGnmSetLsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, uint32_t modifier);
	int32_t  gnmfb_sceGnmSetGsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs);
	int32_t  gnmfb_sceGnmUpdateGsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs);

	int32_t  gnmfb_sceGnmComputeWaitOnAddress(uint32_t* cmd, uint32_t num_dwords, uint64_t addr, uint32_t mask, uint32_t compare_func, uint32_t ref);
	int32_t  gnmfb_sceGnmComputeWaitSemaphore(uint32_t* cmd, uint32_t num_dwords, uint64_t sem_addr, uint32_t behavior);

	int32_t  gnmfb_sceGnmInsertPushMarker(uint32_t* cmd, uint32_t num_dwords, const char* s);
	int32_t  gnmfb_sceGnmInsertSetMarker(uint32_t* cmd, uint32_t num_dwords, const char* s);
	int32_t  gnmfb_sceGnmInsertPushColorMarker(uint32_t* cmd, uint32_t num_dwords, const char* s, uint32_t color);
	int32_t  gnmfb_sceGnmInsertSetColorMarker(uint32_t* cmd, uint32_t num_dwords, const char* s, uint32_t color);
	int32_t  gnmfb_sceGnmInsertPopMarker(uint32_t* cmd, uint32_t num_dwords);
	int32_t  gnmfb_sceGnmInsertDingDongMarker(uint32_t* cmd, uint32_t num_dwords);

	int32_t  gnmfb_sceGnmBeginWorkload(uint32_t stream, uint64_t* workload);
	int32_t  gnmfb_sceGnmEndWorkload(uint64_t workload);
	int32_t  gnmfb_sceGnmCreateWorkloadStream(const char* name, uint32_t* stream);
	int32_t  gnmfb_sceGnmDestroyWorkloadStream(uint32_t stream);

	uint32_t gnmfb_return_zero();
	uint32_t gnmfb_return_not_enabled();
	uint32_t gnmfb_sceGnmDriverTriggerCapture();
	uint32_t gnmfb_sceRazorCaptureImmediate();
	uint32_t gnmfb_sceGnmGetOffChipTessellationBufferSize();
	uint64_t gnmfb_sceGnmGetTheTessellationFactorRingBufferBaseAddress();
	uint32_t gnmfb_sceGnmLogicalCuMaskToPhysicalCuMask(uint32_t se, uint32_t mask);
	uint32_t gnmfb_sceGnmAreSubmitsAllowed();
}
