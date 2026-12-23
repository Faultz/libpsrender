// Ports of the stateless libSceGnmDriver command builders, for processes that only have
// libSceGnmDriver_sys loaded (GnmCompositor). See gnm_dispatch.h for why they are needed.
//
// Each function reproduces the 9.008.031 driver's output byte for byte: the same dwords
// written, the same dwords left untouched, the same return value. libSceGnmDriver.sprx is
// the source for base mode and libSceGnmDriverForNeoMode.sprx for Neo mode; where the two
// differ, gnmfb_neo picks the variant. tools/gnm_fallback_check.py runs the driver's own
// code in an emulator against these and compares the results.
//
// The file only depends on <stdint.h>/<string.h> so the check can build it on the host.
// The driver's fwrite(stderr) diagnostics on bad arguments are not reproduced, only the
// error return.

#include "gnm_fallback.h"

#include <stdint.h>
#include <string.h>

extern "C" {

int gnmfb_neo      = 0; // process runs in Neo mode (libSceGnmDriverForNeoMode semantics)
int gnmfb_neo_flag = 0; // the Neo driver's GPU capability bit (ioctl 0xC0108120 on /dev/gc)

}

namespace
{
	inline void w32(void* base, uint32_t byte_offset, uint32_t v) { memcpy(static_cast<uint8_t*>(base) + byte_offset, &v, 4); }
	inline void w64(void* base, uint32_t byte_offset, uint64_t v) { memcpy(static_cast<uint8_t*>(base) + byte_offset, &v, 8); }

	// sceGnmDrawInitDefaultHardwareState350, base mode: the whole 138-dword image.
	const uint32_t k_hw350_base[138] = {
		0xC0012800, 0x80000000, 0x80000000, 0xC0001200, 0x00000000, 0xC0055800, 0x2EC47FC0, 0xFFFFFFFF, 0x00000000, 0x00000000,
		0x00000000, 0x0000000A, 0xC0017600, 0x00000216, 0xFFFFFFFF, 0xC0017600, 0x00000217, 0xFFFFFFFF, 0xC0017600, 0x00000215,
		0x00000000, 0xC0016900, 0x000002F9, 0x0000002D, 0xC0016900, 0x00000282, 0x00000008, 0xC0016900, 0x00000280, 0x00080008,
		0xC0016900, 0x00000281, 0xFFFF0000, 0xC0016900, 0x00000204, 0x00000000, 0xC0016900, 0x00000206, 0x0000043F, 0xC0016900,
		0x00000083, 0x0000FFFF, 0xC0016900, 0x00000317, 0x00000010, 0xC0016900, 0x000002FA, 0x3F800000, 0xC0016900, 0x000002FC,
		0x3F800000, 0xC0016900, 0x000002FB, 0x3F800000, 0xC0016900, 0x000002FD, 0x3F800000, 0xC0016900, 0x00000202, 0x00CC0010,
		0xC0016900, 0x0000030E, 0xFFFFFFFF, 0xC0016900, 0x0000030F, 0xFFFFFFFF, 0xC0002F00, 0x00000001, 0xC0017600, 0x00000007,
		0x001701FF, 0xC0017600, 0x00000046, 0x001701FD, 0xC0017600, 0x00000087, 0x001701FF, 0xC0017600, 0x000000C7, 0x001701FD,
		0xC0017600, 0x00000107, 0x00000017, 0xC0017600, 0x00000147, 0x001701FD, 0xC0017600, 0x00000047, 0x0000001C, 0xC0016900,
		0x000001B1, 0x00000002, 0xC0016900, 0x00000101, 0x00000000, 0xC0016900, 0x00000100, 0xFFFFFFFF, 0xC0016900, 0x00000103,
		0x00000000, 0xC0016900, 0x00000284, 0x00000000, 0xC0016900, 0x00000290, 0x00000000, 0xC0016900, 0x000002AE, 0x00000000,
		0xC0016900, 0x00000102, 0x00000000, 0xC0016900, 0x00000292, 0x00000000, 0xC0016900, 0x00000293, 0x06020000, 0xC0016900,
		0x000002F8, 0x00000000, 0xC0016900, 0x000002DE, 0x000001E9, 0xC0036900, 0x00000295, 0x00000100, 0x00000100, 0x00000004,
		0xC0017900, 0x00000200, 0xE0000000, 0xC0016900, 0x000002AA, 0x000000FF, 0xC0761000, 0x00000000,
	};

	// Neo mode: the first 140 dwords; the VGT packet after them depends on gnmfb_neo_flag.
	const uint32_t k_hw350_neo[140] = {
		0xC0012800, 0x80000000, 0x80000000, 0xC0001200, 0x00000000, 0xC0055800, 0x2EC47FC0, 0xFFFFFFFF, 0x00000000, 0x00000000,
		0x00000000, 0x0000000A, 0xC0017600, 0x00000216, 0xFFFFFFFF, 0xC0017600, 0x00000217, 0xFFFFFFFF, 0xC0017600, 0x00000219,
		0xFFFFFFFF, 0xC0017600, 0x0000021A, 0xFFFFFFFF, 0xC0017600, 0x00000215, 0x00000000, 0xC0016900, 0x000002F9, 0x0000002D,
		0xC0016900, 0x00000282, 0x00000008, 0xC0016900, 0x00000280, 0x00080008, 0xC0016900, 0x00000281, 0xFFFF0000, 0xC0016900,
		0x00000204, 0x00000000, 0xC0016900, 0x00000206, 0x0000043F, 0xC0016900, 0x00000083, 0x0000FFFF, 0xC0016900, 0x00000317,
		0x00000010, 0xC0016900, 0x000002FA, 0x3F800000, 0xC0016900, 0x000002FC, 0x3F800000, 0xC0016900, 0x000002FB, 0x3F800000,
		0xC0016900, 0x000002FD, 0x3F800000, 0xC0016900, 0x00000202, 0x00CC0010, 0xC0016900, 0x0000030E, 0xFFFFFFFF, 0xC0016900,
		0x0000030F, 0xFFFFFFFF, 0xC0002F00, 0x00000001, 0xC0017600, 0x00000007, 0x001701FF, 0xC0017600, 0x00000046, 0x001701FD,
		0xC0017600, 0x00000087, 0x001701FF, 0xC0017600, 0x000000C7, 0x001701FD, 0xC0017600, 0x00000107, 0x00000017, 0xC0017600,
		0x00000147, 0x001701FD, 0xC0017600, 0x00000047, 0x0000001C, 0xC0016900, 0x000001B1, 0x00000002, 0xC0016900, 0x00000101,
		0x00000000, 0xC0016900, 0x00000100, 0xFFFFFFFF, 0xC0016900, 0x00000103, 0x00000000, 0xC0016900, 0x00000284, 0x00000000,
		0xC0016900, 0x00000290, 0x00000000, 0xC0016900, 0x000002AE, 0x00000000, 0xC0016900, 0x00000102, 0x00000000, 0xC0016900,
		0x00000292, 0x00000000, 0xC0016900, 0x00000293, 0x06020000, 0xC0016900, 0x000002F8, 0x00000000, 0xC0016900, 0x000002DE,
		0x000001E9, 0xC0026900, 0x000000EB, 0xFF00FF00, 0x0000FF00, 0xC0036900, 0x00000295, 0x00000100, 0x00000100, 0x00000004,
	};

	// sceGnmDrawInitToDefaultContextState400, base mode: the whole 98-dword image.
	const uint32_t k_ctx400_base[98] = {
		0xC0012800, 0x80000000, 0x80000000, 0xC0001200, 0x00000000, 0xC0016900, 0x000002F9, 0x0000002D, 0xC0016900, 0x00000282,
		0x00000008, 0xC0016900, 0x00000280, 0x00080008, 0xC0016900, 0x00000281, 0xFFFF0000, 0xC0016900, 0x00000204, 0x00000000,
		0xC0016900, 0x00000206, 0x0000043F, 0xC0016900, 0x00000083, 0x0000FFFF, 0xC0016900, 0x00000317, 0x00000010, 0xC0016900,
		0x000002FA, 0x3F800000, 0xC0016900, 0x000002FC, 0x3F800000, 0xC0016900, 0x000002FB, 0x3F800000, 0xC0016900, 0x000002FD,
		0x3F800000, 0xC0016900, 0x00000202, 0x00CC0010, 0xC0016900, 0x0000030E, 0xFFFFFFFF, 0xC0016900, 0x0000030F, 0xFFFFFFFF,
		0xC0002F00, 0x00000001, 0xC0016900, 0x000001B1, 0x00000002, 0xC0016900, 0x00000101, 0x00000000, 0xC0016900, 0x00000100,
		0xFFFFFFFF, 0xC0016900, 0x00000103, 0x00000000, 0xC0016900, 0x00000284, 0x00000000, 0xC0016900, 0x00000290, 0x00000000,
		0xC0016900, 0x000002AE, 0x00000000, 0xC0016900, 0x00000102, 0x00000000, 0xC0016900, 0x00000292, 0x00000000, 0xC0016900,
		0x00000293, 0x06020000, 0xC0016900, 0x000002F8, 0x00000000, 0xC0016900, 0x000002DE, 0x000001E9, 0xC0036900, 0x00000295,
		0x00000100, 0x00000100, 0x00000004, 0xC0016900, 0x000002AA, 0x000000FF, 0xC09E1000, 0x00000000,
	};

	// Neo mode: the first 96 dwords.
	const uint32_t k_ctx400_neo[96] = {
		0xC0012800, 0x80000000, 0x80000000, 0xC0001200, 0x00000000, 0xC0016900, 0x000002F9, 0x0000002D, 0xC0016900, 0x00000282,
		0x00000008, 0xC0016900, 0x00000280, 0x00080008, 0xC0016900, 0x00000281, 0xFFFF0000, 0xC0016900, 0x00000204, 0x00000000,
		0xC0016900, 0x00000206, 0x0000043F, 0xC0016900, 0x00000083, 0x0000FFFF, 0xC0016900, 0x00000317, 0x00000010, 0xC0016900,
		0x000002FA, 0x3F800000, 0xC0016900, 0x000002FC, 0x3F800000, 0xC0016900, 0x000002FB, 0x3F800000, 0xC0016900, 0x000002FD,
		0x3F800000, 0xC0016900, 0x00000202, 0x00CC0010, 0xC0016900, 0x0000030E, 0xFFFFFFFF, 0xC0016900, 0x0000030F, 0xFFFFFFFF,
		0xC0002F00, 0x00000001, 0xC0016900, 0x000001B1, 0x00000002, 0xC0016900, 0x00000101, 0x00000000, 0xC0016900, 0x00000100,
		0xFFFFFFFF, 0xC0016900, 0x00000103, 0x00000000, 0xC0016900, 0x00000284, 0x00000000, 0xC0016900, 0x00000290, 0x00000000,
		0xC0016900, 0x000002AE, 0x00000000, 0xC0016900, 0x00000102, 0x00000000, 0xC0016900, 0x00000292, 0x00000000, 0xC0016900,
		0x00000293, 0x06020000, 0xC0016900, 0x000002F8, 0x00000000, 0xC0016900, 0x000002DE, 0x000001E9, 0xC0026900, 0x000000EB,
		0xFF00FF00, 0x0000FF00, 0xC0036900, 0x00000295, 0x00000100, 0x00000100,
	};

	// The Neo driver's VGT_..._CNTL packet (3 dwords), chosen by its capability bit.
	void write_neo_vgt(void* p, uint32_t off)
	{
		const bool f = gnmfb_neo_flag != 0;
		w32(p, off + 0, ((f ? 0u : 1u) << 12) | 0xC0016900);
		w32(p, off + 4, f ? 0x100002AA : 0x40000258);
		w32(p, off + 8, f ? 0x000D00FF : 0x006D007F);
	}

	// The 12-dword "no pixel shader" block setPsShader(nullptr) writes. Same in both drivers.
	const uint32_t k_ps_null[12]        = { 0xC0027600, 0x00000008, 0x00000000, 0x00000000, 0xC0016900, 0x00000203, 0x00000000, 0xC0016900, 0x0000008F, 0x0000000F, 0xC01C1000, 0x00000000 };
	const uint32_t k_ps_update_null[12] = { 0xC0027600, 0x00000008, 0x00000000, 0x00000000, 0xC0011000, 0xC01E0203, 0x00000000, 0xC0016900, 0x0000008F, 0x0000000F, 0xC01C1000, 0x00000000 };

	int32_t marker(uint32_t* cmd, uint32_t num_dwords, const char* s, uint32_t tag)
	{
		if (!cmd || !s)
			return -1;
		const uint32_t len   = static_cast<uint32_t>(strlen(s));
		const uint32_t body  = ((len + 8) >> 2) + 2 * ((len + 12) >> 3);
		if (body + 2 != num_dwords)
			return -1;
		cmd[0] = (body << 16) | 0xC0001000;
		cmd[1] = tag;
		memcpy(cmd + 2, s, len + 1);
		memset(reinterpret_cast<uint8_t*>(cmd) + 8 + len + 1, 0, 4 * body - (len + 1));
		return 0;
	}

	int32_t color_marker(uint32_t* cmd, uint32_t num_dwords, const char* s, uint32_t color, uint32_t tag)
	{
		if (!cmd || !s)
			return -1;
		const uint32_t len  = static_cast<uint32_t>(strlen(s));
		const uint32_t body = ((len + 12) >> 2) + 2 * ((len + 16) >> 3);
		if (body + 2 != num_dwords)
			return -1;
		cmd[0] = (body << 16) | 0xC0001000;
		cmd[1] = tag;
		memcpy(cmd + 2, s, len + 1);
		uint8_t* const after = reinterpret_cast<uint8_t*>(cmd) + 8 + len + 1;
		memcpy(after, &color, 4);
		memset(after + 4, 0, 4 * body - len - 5);
		return 0;
	}

	// Vs/Es/Cs/Ls modifier merge: the modifier replaces the masked-off bits of the rsrc2 word.
	inline uint32_t merge_modifier(uint32_t rsrc, uint32_t modifier, uint32_t keep_mask)
	{
		return modifier ? (modifier | (rsrc & keep_mask)) : rsrc;
	}
}

extern "C" {

// ── Draws ──────────────────────────────────────────────────────────────────────────────

int32_t gnmfb_sceGnmDrawIndex(uint32_t* cmd, uint32_t num_dwords, uint32_t index_count, uint64_t index_addr, uint32_t modifier)
{
	if (!cmd || num_dwords != 10 || !index_addr || (index_addr & 1) || (modifier & 0x1FFFFFFE))
		return -1;
	cmd[0] = (modifier & 1) | 0xC0042700;
	cmd[1] = index_count;
	cmd[2] = static_cast<uint32_t>(index_addr) & 0xFFFFFFFE;
	cmd[3] = static_cast<uint32_t>(index_addr >> 32);
	cmd[4] = index_count;
	cmd[5] = gnmfb_neo ? (modifier & 0xE0000000) : 0;
	cmd[6] = 0xC0021000;
	cmd[7] = 0;
	return 0;
}

int32_t gnmfb_sceGnmDrawIndexAuto(uint32_t* cmd, uint32_t num_dwords, uint32_t index_count, uint32_t modifier)
{
	if (!cmd || num_dwords != 7 || (modifier & 0x1FFFFFFE))
		return -1;
	cmd[0] = (modifier & 1) | 0xC0012D00;
	cmd[1] = index_count;
	cmd[2] = gnmfb_neo ? ((modifier & 0xE0000000) | 2) : 2;
	cmd[3] = 0xC0021000;
	cmd[4] = 0;
	return 0;
}

int32_t gnmfb_sceGnmDrawIndexOffset(uint32_t* cmd, uint32_t num_dwords, uint32_t index_offset, uint32_t index_count, uint32_t modifier)
{
	if (!cmd || num_dwords != 9)
		return -1;
	cmd[0] = (modifier & 1) | 0xC0033500;
	cmd[1] = index_count;
	cmd[2] = index_offset;
	cmd[3] = index_count;
	cmd[4] = gnmfb_neo ? (modifier & 0xE0000000) : 0;
	cmd[5] = 0xC0021000;
	cmd[6] = 0;
	return 0;
}

int32_t gnmfb_sceGnmDrawOpaqueAuto(uint32_t* cmd, uint32_t num_dwords, uint32_t modifier)
{
	if (!cmd || num_dwords != 7 || (modifier & 0x1FFFFFFE))
		return -1;
	cmd[0] = (modifier & 1) | 0xC0012D00;
	cmd[1] = 0x10;
	cmd[2] = gnmfb_neo ? ((modifier & 0xE0000000) | 0x42) : 0x42;
	cmd[3] = 0xC0021000;
	cmd[4] = 0;
	return 0;
}

// ── Dispatches ─────────────────────────────────────────────────────────────────────────

int32_t gnmfb_sceGnmDispatchDirect(uint32_t* cmd, uint32_t num_dwords, uint32_t x, uint32_t y, uint32_t z, uint32_t modifier)
{
	if (!cmd || num_dwords != 9 || static_cast<int32_t>(x | y | z) < 0)
		return -1;
	cmd[0] = (modifier & 1) | 0xC0031502;
	cmd[1] = x;
	cmd[2] = y;
	cmd[3] = z;
	cmd[4] = (modifier & 0x18) | 1;
	cmd[5] = 0xC0021000;
	cmd[6] = 0;
	return 0;
}

int32_t gnmfb_sceGnmDispatchIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset, uint32_t modifier)
{
	if (!cmd || num_dwords != 7)
		return -1;
	cmd[0] = (modifier & 1) | 0xC0011602;
	cmd[1] = data_offset;
	cmd[2] = (modifier & 0x18) | 1;
	cmd[3] = 0xC0021000;
	cmd[4] = 0;
	return 0;
}

int32_t gnmfb_sceGnmDispatchIndirectOnMec(uint32_t* cmd, uint32_t num_dwords, uint64_t args, uint32_t modifier)
{
	if (!cmd || num_dwords != 8 || !args || (args & 3))
		return -1;
	cmd[0] = (modifier & 1) | 0xC0021602;
	cmd[1] = static_cast<uint32_t>(args);
	cmd[2] = static_cast<uint32_t>(args >> 32);
	cmd[3] = (modifier & 0x18) | 1;
	cmd[4] = 0xC0021000;
	cmd[5] = 0;
	return 0;
}

uint32_t gnmfb_sceGnmDispatchInitDefaultHardwareState(uint32_t* cmd, uint32_t num_dwords)
{
	if (num_dwords < 0x100)
		return 0;

	static const uint32_t k_base[8] = { 0xC0017602, 0x00000216, 0xFFFFFFFF, 0xC0017602, 0x00000217, 0xFFFFFFFF, 0xC0017602, 0x00000215 };
	static const uint32_t k_neo[16] = { 0xC0017602, 0x00000216, 0xFFFFFFFF, 0xC0017602, 0x00000217, 0xFFFFFFFF, 0xC0017602, 0x00000219,
		0xFFFFFFFF, 0xC0017602, 0x0000021A, 0xFFFFFFFF, 0xC0017602, 0x00000215, 0x00000170, 0xC0055800 };

	if (gnmfb_neo)
	{
		memcpy(cmd, k_neo, sizeof(k_neo));
		cmd[16] = 0x28000000;
		cmd[17] = cmd[18] = cmd[19] = cmd[20] = 0;
		cmd[21] = 0x0000000A;
		cmd[22] = 0xC0E81000;
		cmd[23] = 0;
	}
	else
	{
		memcpy(cmd, k_base, sizeof(k_base));
		cmd[8]  = 0x00000170;
		cmd[9]  = 0xC0055800;
		cmd[10] = 0x28000000;
		cmd[11] = cmd[12] = cmd[13] = cmd[14] = 0;
		cmd[15] = 0x0000000A;
		cmd[16] = 0xC0EE1000;
		cmd[17] = 0;
	}
	return 256;
}

// ── Default state ──────────────────────────────────────────────────────────────────────

uint32_t gnmfb_sceGnmDrawInitDefaultHardwareState350(uint32_t* cmd, uint32_t num_dwords)
{
	if (num_dwords < 0x100)
		return 0;

	if (gnmfb_neo)
	{
		memcpy(cmd, k_hw350_neo, sizeof(k_hw350_neo));
		cmd[140] = 0xC0017900;
		cmd[141] = 0x00000200;
		cmd[142] = 0xE0000000;
		write_neo_vgt(cmd, 143 * 4);
		cmd[146] = 0xC06C1000;
		cmd[147] = 0;
	}
	else
	{
		memcpy(cmd, k_hw350_base, sizeof(k_hw350_base));
	}
	return 256;
}

uint32_t gnmfb_sceGnmDrawInitToDefaultContextState400(uint32_t* cmd, uint32_t num_dwords)
{
	if (num_dwords != 256)
		return 0;

	if (gnmfb_neo)
	{
		memcpy(cmd, k_ctx400_neo, sizeof(k_ctx400_neo));
		cmd[96] = 4;
		write_neo_vgt(cmd, 97 * 4);
		cmd[100] = 0xC09A1000;
		cmd[101] = 0;
	}
	else
	{
		memcpy(cmd, k_ctx400_base, sizeof(k_ctx400_base));
	}
	return 256;
}

int32_t gnmfb_sceGnmResetVgtControl(uint32_t* cmd, uint32_t num_dwords)
{
	if (!cmd || num_dwords != 3)
		return -1;
	if (gnmfb_neo)
	{
		write_neo_vgt(cmd, 0);
	}
	else
	{
		cmd[0] = 0xC0016900;
		cmd[1] = 0x000002AA;
		cmd[2] = 0x000000FF;
	}
	return 0;
}

int32_t gnmfb_sceGnmSetVgtControl(uint32_t* cmd, uint32_t num_dwords, uint32_t prim_group_size_minus_one, uint32_t partial_vs_wave, uint32_t wd_switch_only_on_eop)
{
	if (!cmd || num_dwords != 3 || prim_group_size_minus_one > 0xFF || (partial_vs_wave | wd_switch_only_on_eop) > 1)
		return -1;

	if (!gnmfb_neo)
	{
		cmd[0] = 0xC0016900;
		cmd[1] = 0x000002AA;
		cmd[2] = prim_group_size_minus_one | ((partial_vs_wave & 1) << 16);
		return 0;
	}

	const uint32_t eop = wd_switch_only_on_eop;
	uint32_t v = ((eop == 0 ? 1u : 0u) << 19) | ((eop != 0 ? 1u : 0u) << 20) | prim_group_size_minus_one | ((partial_vs_wave & 1) << 16) | 0x40000;
	if (!eop)
		v = (v & 0x1CFFFF) | 0x10000;

	if (gnmfb_neo_flag)
	{
		cmd[0] = 0xC0016900;
		cmd[1] = 0x100002AA;
	}
	else
	{
		v |= 0x600000;
		cmd[0] = 0xC0017900;
		cmd[1] = 0x40000258;
	}
	cmd[2] = v;
	return 0;
}

// ── Shaders ────────────────────────────────────────────────────────────────────────────
// `regs` is the stage's register block (VsStageRegisters, PsStageRegisters, ...) as dwords.

int32_t gnmfb_sceGnmSetVsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, uint32_t modifier)
{
	if (!cmd || num_dwords < 0x1D || !regs || (modifier & 0xFCFFFC3F) || regs[1])
		return -1;
	cmd[0]  = 0xC0027600; cmd[1]  = 0x48; cmd[2] = regs[0]; cmd[3] = 0;
	cmd[4]  = 0xC0027600; cmd[5]  = 0x4A; cmd[6] = merge_modifier(regs[2], modifier, 0xFCFFFC3F); cmd[7] = regs[3];
	cmd[8]  = 0xC0016900; cmd[9]  = 0x207; cmd[10] = regs[6];
	cmd[11] = 0xC0016900; cmd[12] = 0x1B1; cmd[13] = regs[4];
	cmd[14] = 0xC0016900; cmd[15] = 0x1C3; cmd[16] = regs[5];
	cmd[17] = 0xC00A1000; cmd[18] = 0;
	return 0;
}

int32_t gnmfb_sceGnmUpdateVsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, uint32_t modifier)
{
	if (!cmd || num_dwords < 0x1D || !regs || (modifier & 0xFCFFFC3F) || regs[1])
		return -1;
	cmd[0]  = 0xC0027600; cmd[1]  = 0x48; cmd[2] = regs[0]; cmd[3] = 0;
	cmd[4]  = 0xC0027600; cmd[5]  = 0x4A; cmd[6] = merge_modifier(regs[2], modifier, 0xFCFFFC3F); cmd[7] = regs[3];
	cmd[8]  = 0xC0011000; cmd[9]  = 0xC01E0207; cmd[10] = regs[6];
	cmd[11] = 0xC0011000; cmd[12] = 0xC01E01B1; cmd[13] = regs[4];
	cmd[14] = 0xC0011000; cmd[15] = 0xC01E01C3; cmd[16] = regs[5];
	cmd[17] = 0xC00A1000; cmd[18] = 0;
	return 0;
}

int32_t gnmfb_sceGnmSetPsShader350(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs)
{
	if (!cmd || num_dwords < 0x28)
		return -1;
	if (!regs)
	{
		memcpy(cmd, k_ps_null, sizeof(k_ps_null));
		return 0;
	}
	if (regs[1])
		return -1;
	cmd[0]  = 0xC0027600; cmd[1]  = 0x08; cmd[2] = regs[0]; cmd[3] = 0;
	cmd[4]  = 0xC0027600; cmd[5]  = 0x0A; cmd[6] = regs[2]; cmd[7] = regs[3];
	cmd[8]  = 0xC0026900; cmd[9]  = 0x1C4; cmd[10] = regs[4]; cmd[11] = regs[5];
	cmd[12] = 0xC0026900; cmd[13] = 0x1B3; cmd[14] = regs[6]; cmd[15] = regs[7];
	cmd[16] = 0xC0016900; cmd[17] = 0x1B6; cmd[18] = regs[8];
	cmd[19] = 0xC0016900; cmd[20] = 0x1B8; cmd[21] = regs[9];
	cmd[22] = 0xC0016900; cmd[23] = 0x203; cmd[24] = regs[10];
	cmd[25] = 0xC0016900; cmd[26] = 0x08F; cmd[27] = regs[11];
	cmd[28] = 0xC00A1000; cmd[29] = 0;
	return 0;
}

int32_t gnmfb_sceGnmUpdatePsShader350(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs)
{
	if (!cmd || num_dwords < 0x28)
		return -1;
	if (!regs)
	{
		memcpy(cmd, k_ps_update_null, sizeof(k_ps_update_null));
		return 0;
	}
	if (regs[1])
		return -1;
	cmd[0]  = 0xC0027600; cmd[1]  = 0x08; cmd[2] = regs[0]; cmd[3] = 0;
	cmd[4]  = 0xC0027600; cmd[5]  = 0x0A; cmd[6] = regs[2]; cmd[7] = regs[3];
	cmd[8]  = 0xC0021000; cmd[9]  = 0xC01E01C4; cmd[10] = regs[4]; cmd[11] = regs[5];
	cmd[12] = 0xC0021000; cmd[13] = 0xC01E01B3; cmd[14] = regs[6]; cmd[15] = regs[7];
	cmd[16] = 0xC0011000; cmd[17] = 0xC01E01B6; cmd[18] = regs[8];
	cmd[19] = 0xC0011000; cmd[20] = 0xC01E01B8; cmd[21] = regs[9];
	cmd[22] = 0xC0011000; cmd[23] = 0xC01E0203; cmd[24] = regs[10];
	cmd[25] = 0xC0011000; cmd[26] = 0xC01E008F; cmd[27] = regs[11];
	cmd[28] = 0xC00A1000; cmd[29] = 0;
	return 0;
}

int32_t gnmfb_sceGnmSetCsShaderWithModifier(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, uint32_t modifier)
{
	if (!cmd || num_dwords < 0x19 || !regs || (modifier & 0xFFFFFC3F) || regs[1])
		return -1;
	cmd[0]  = 0xC0027602; cmd[1]  = 0x20C; cmd[2] = regs[0]; cmd[3] = 0;
	cmd[4]  = 0xC0027602; cmd[5]  = 0x212; cmd[6] = merge_modifier(regs[2], modifier, 0xFFFFFC3F); cmd[7] = regs[3];
	cmd[8]  = 0xC0037602; cmd[9]  = 0x207; cmd[10] = regs[4]; cmd[11] = regs[5]; cmd[12] = regs[6];
	cmd[13] = 0xC00A1000; cmd[14] = 0;
	return 0;
}

int32_t gnmfb_sceGnmSetEsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, uint32_t modifier)
{
	if (!cmd || num_dwords < 0x14 || !regs || (modifier & 0xFCFFFC3F) || regs[1])
		return -1;
	cmd[0] = 0xC0027600; cmd[1] = 0xC8; cmd[2] = regs[0]; cmd[3] = 0;
	cmd[4] = 0xC0027600; cmd[5] = 0xCA; cmd[6] = merge_modifier(regs[2], modifier, 0xFCFFFC3F); cmd[7] = regs[3];
	cmd[8] = 0xC00A1000; cmd[9] = 0;
	return 0;
}

int32_t gnmfb_sceGnmSetLsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, uint32_t modifier)
{
	if (!cmd || num_dwords < 0x17 || !regs)
		return -1;
	const uint32_t keep = (modifier & 0xFFFFFC3F) ? 0xFCFFFC3F : 0xFFFFFC3F;
	if ((modifier & keep) || regs[1])
		return -1;
	cmd[0]  = 0xC0027600; cmd[1]  = 0x148; cmd[2] = regs[0]; cmd[3] = 0;
	cmd[4]  = 0xC0017600; cmd[5]  = 0x14B; cmd[6] = regs[3];
	cmd[7]  = 0xC0027600; cmd[8]  = 0x14A; cmd[9] = merge_modifier(regs[2], modifier, keep); cmd[10] = regs[3];
	cmd[11] = 0xC00A1000; cmd[12] = 0;
	return 0;
}

static int32_t gs_shader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs, bool update)
{
	if (!cmd || num_dwords < 0x1D || !regs || regs[1])
		return -1;
	const uint32_t hdr = update ? 0xC0011000 : 0xC0016900;
	const uint32_t tag = update ? 0xC01E0000 : 0;
	cmd[0]  = 0xC0027600; cmd[1]  = 0x88; cmd[2] = regs[0]; cmd[3] = 0;
	cmd[4]  = 0xC0027600; cmd[5]  = 0x8A; cmd[6] = regs[2]; cmd[7] = regs[3];
	cmd[8]  = hdr; cmd[9]  = tag | 0x2E5; cmd[10] = regs[4];
	cmd[11] = hdr; cmd[12] = tag | 0x29B; cmd[13] = regs[5];
	cmd[14] = hdr; cmd[15] = tag | 0x2E4; cmd[16] = regs[6];
	cmd[17] = 0xC00A1000; cmd[18] = 0;
	return 0;
}

int32_t gnmfb_sceGnmSetGsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs)    { return gs_shader(cmd, num_dwords, regs, false); }
int32_t gnmfb_sceGnmUpdateGsShader(uint32_t* cmd, uint32_t num_dwords, const uint32_t* regs) { return gs_shader(cmd, num_dwords, regs, true); }

// ── Compute waits ──────────────────────────────────────────────────────────────────────

int32_t gnmfb_sceGnmComputeWaitOnAddress(uint32_t* cmd, uint32_t num_dwords, uint64_t addr, uint32_t mask, uint32_t compare_func, uint32_t ref)
{
	if (!cmd || num_dwords != 14)
		return -1;
	cmd[0]  = 0xC0021000;
	cmd[1]  = 0;
	cmd[4]  = 0xC0053C00;
	cmd[5]  = (compare_func & 7) | ((addr > 0xFFFF ? 1u : 0u) << 4);
	cmd[6]  = static_cast<uint32_t>(addr) & (addr < 0x10000 ? 0xFFFFu : 0xFFFFFFFCu);
	cmd[7]  = static_cast<uint32_t>(addr >> 32) & 0xFFFF;
	cmd[8]  = ref;
	cmd[9]  = mask;
	cmd[10] = 0x0000000A;
	cmd[11] = 0xC0011000;
	cmd[12] = 0;
	return 0;
}

int32_t gnmfb_sceGnmComputeWaitSemaphore(uint32_t* cmd, uint32_t num_dwords, uint64_t sem_addr, uint32_t behavior)
{
	if (!cmd || num_dwords != 10)
		return -1;
	cmd[0] = 0xC0021000;
	cmd[1] = 0;
	cmd[4] = 0xC0013900;
	cmd[5] = static_cast<uint32_t>(sem_addr);
	cmd[6] = ((behavior & 1) << 20) + (static_cast<uint32_t>(sem_addr >> 32) & 0xFFFF) - 0x20000000;
	cmd[7] = 0xC0011000;
	cmd[8] = 0;
	return 0;
}

// ── Markers ────────────────────────────────────────────────────────────────────────────

int32_t gnmfb_sceGnmInsertPushMarker(uint32_t* cmd, uint32_t num_dwords, const char* s) { return marker(cmd, num_dwords, s, 0x68750001); }
int32_t gnmfb_sceGnmInsertSetMarker(uint32_t* cmd, uint32_t num_dwords, const char* s)  { return marker(cmd, num_dwords, s, 0x68750003); }
int32_t gnmfb_sceGnmInsertPushColorMarker(uint32_t* cmd, uint32_t num_dwords, const char* s, uint32_t color) { return color_marker(cmd, num_dwords, s, color, 0x6875000E); }
int32_t gnmfb_sceGnmInsertSetColorMarker(uint32_t* cmd, uint32_t num_dwords, const char* s, uint32_t color)  { return color_marker(cmd, num_dwords, s, color, 0x6875000F); }

int32_t gnmfb_sceGnmInsertPopMarker(uint32_t* cmd, uint32_t num_dwords)
{
	if (!cmd || num_dwords != 6)
		return -1;
	cmd[0] = 0xC0041000;
	cmd[1] = 0x68750002;
	cmd[2] = cmd[3] = cmd[4] = cmd[5] = 0;
	return 0;
}

int32_t gnmfb_sceGnmInsertDingDongMarker(uint32_t* cmd, uint32_t num_dwords)
{
	if (!cmd || num_dwords != 4)
		return -1;
	cmd[0] = 0xC0021000;
	cmd[1] = cmd[2] = cmd[3] = 0;
	return 0;
}

// ── Workloads (bookkeeping only in the driver too) ─────────────────────────────────────

int32_t gnmfb_sceGnmBeginWorkload(uint32_t stream, uint64_t* workload)
{
	if (!workload)
		return 3;
	*workload = stream < 0x10 ? 1 : 0;
	return stream > 0xF ? 1 : 0;
}

int32_t gnmfb_sceGnmEndWorkload(uint64_t workload)
{
	return (workload == 0 || (workload >> 56) > 0xF) ? 2 : 0;
}

int32_t gnmfb_sceGnmCreateWorkloadStream(const char* name, uint32_t* stream)
{
	if (!name || !stream)
		return 3;
	*stream = 1;
	return 0;
}

int32_t gnmfb_sceGnmDestroyWorkloadStream(uint32_t stream)
{
	return (stream - 1) > 0xE ? 1 : 0;
}

// ── Queries the retail driver answers with a constant ──────────────────────────────────

uint32_t gnmfb_return_zero() { return 0; }
uint32_t gnmfb_return_not_enabled() { return 0x8EEE00FF; } // retail: resource registration and friends are off
uint32_t gnmfb_sceGnmDriverTriggerCapture() { return 0x80D15001; }
uint32_t gnmfb_sceRazorCaptureImmediate() { return 0x80D1500F; }
uint32_t gnmfb_sceGnmGetOffChipTessellationBufferSize() { return gnmfb_neo ? 0x1000000 : 0x800000; }
uint64_t gnmfb_sceGnmGetTheTessellationFactorRingBufferBaseAddress() { return 0xFF0000000ull; }
uint32_t gnmfb_sceGnmLogicalCuMaskToPhysicalCuMask(uint32_t se, uint32_t mask) { (void)se; return mask; }

// The driver reads a flag its own module_start set; nothing here can stop a submit.
uint32_t gnmfb_sceGnmAreSubmitsAllowed() { return 1; }

}
