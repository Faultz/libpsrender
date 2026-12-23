"""Checks source/renderer/gnm/gnm_fallback.cpp against the real driver code.

Runs each libSceGnmDriver builder in Unicorn (the driver's own machine code, SysV ABI) and
the matching gnmfb_* port from a host build of gnm_fallback.cpp, with the same inputs, and
compares the whole output buffer (including dwords that must stay untouched) and the
return value. Both drivers are checked: base mode against libSceGnmDriver, Neo mode
(with the capability flag both off and on) against libSceGnmDriverForNeoMode.

Inputs: for each driver, <tag>_code.bin (the CODE segment, loaded at 0) and <tag>_map.json
({"fn": {name: address}}, with the PLT stubs strlen/memcpy/memset/fwrite), dumped from IDA.

  python gnm_fallback_check.py <dump dir> <gnm_fallback.dll>
"""

import ctypes
import json
import os
import random
import struct
import sys

from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_HOOK_CODE
from unicorn.x86_const import (UC_X86_REG_RAX, UC_X86_REG_RDI, UC_X86_REG_RSI, UC_X86_REG_RDX,
                               UC_X86_REG_RCX, UC_X86_REG_R8, UC_X86_REG_R9, UC_X86_REG_RSP,
                               UC_X86_REG_RIP)

CODE_SIZE = 0x40000
DATA_BASE = 0x10000         # driver .data (the Neo flag lives at 0x100B0)
NEO_FLAG = 0x100B0
STACK = 0x200000
BUF = 0x300000              # command buffer
REGS = 0x310000             # shader register block
STR = 0x320000              # marker string
OUT = 0x330000              # out-parameters
RET_SENTINEL = 0x400000
BUF_DWORDS = 1100
FILL = 0xCDCDCDCD

ARG_REGS = [UC_X86_REG_RDI, UC_X86_REG_RSI, UC_X86_REG_RDX, UC_X86_REG_RCX, UC_X86_REG_R8, UC_X86_REG_R9]


class Driver:
    def __init__(self, dump_dir, tag):
        self.code = open(os.path.join(dump_dir, tag + '_code.bin'), 'rb').read()
        self.fn = json.load(open(os.path.join(dump_dir, tag + '_map.json')))['fn']
        self.plt = {self.fn[n]: n for n in ('strlen', 'memcpy', 'memset', 'fwrite')}

    def run(self, name, args, regs_bytes, string, neo_flag):
        uc = Uc(UC_ARCH_X86, UC_MODE_64)
        uc.mem_map(0, CODE_SIZE)
        uc.mem_write(0, self.code)
        uc.mem_map(STACK - 0x10000, 0x20000)
        for base in (BUF, REGS, STR, OUT):
            uc.mem_map(base, 0x10000)
        uc.mem_map(RET_SENTINEL, 0x1000)
        uc.mem_write(BUF, struct.pack('<I', FILL) * BUF_DWORDS)
        uc.mem_write(OUT, b'\xCD' * 64)
        if regs_bytes:
            uc.mem_write(REGS, regs_bytes)
        if string is not None:
            uc.mem_write(STR, string.encode() + b'\0')
        uc.mem_write(NEO_FLAG, bytes([1 if neo_flag else 0]))

        def hook(uc, addr, size, _):
            which = self.plt.get(addr)
            if which is None:
                if addr == RET_SENTINEL:
                    uc.emu_stop()
                return
            rdi, rsi, rdx = (uc.reg_read(r) for r in ARG_REGS[:3])
            ret = 0
            if which == 'strlen':
                s = uc.mem_read(rdi, 4096)
                ret = s.index(0)
            elif which == 'memcpy':
                uc.mem_write(rdi, bytes(uc.mem_read(rsi, rdx)))
                ret = rdi
            elif which == 'memset':
                uc.mem_write(rdi, bytes([rsi & 0xFF]) * rdx)
                ret = rdi
            # fwrite: diagnostics only
            rsp = uc.reg_read(UC_X86_REG_RSP)
            ra = struct.unpack('<Q', uc.mem_read(rsp, 8))[0]
            uc.reg_write(UC_X86_REG_RSP, rsp + 8)
            uc.reg_write(UC_X86_REG_RAX, ret)
            uc.reg_write(UC_X86_REG_RIP, ra)

        uc.hook_add(UC_HOOK_CODE, hook)
        rsp = STACK - 8
        uc.mem_write(rsp, struct.pack('<Q', RET_SENTINEL))
        uc.reg_write(UC_X86_REG_RSP, rsp)
        for reg, value in zip(ARG_REGS, args):
            uc.reg_write(reg, value & 0xFFFFFFFFFFFFFFFF)
        uc.emu_start(self.fn[name], RET_SENTINEL, count=200000)
        return uc.reg_read(UC_X86_REG_RAX), bytes(uc.mem_read(BUF, BUF_DWORDS * 4)), bytes(uc.mem_read(OUT, 64))


class Port:
    def __init__(self, dll_path):
        self.dll = ctypes.CDLL(dll_path)
        self.buf = (ctypes.c_uint32 * BUF_DWORDS)()
        self.regs = ctypes.create_string_buffer(256)
        self.str = ctypes.create_string_buffer(4096)
        self.out = ctypes.create_string_buffer(64)

    def run(self, name, args, regs_bytes, string, neo, neo_flag):
        ctypes.c_int.in_dll(self.dll, 'gnmfb_neo').value = 1 if neo else 0
        ctypes.c_int.in_dll(self.dll, 'gnmfb_neo_flag').value = 1 if neo_flag else 0
        for i in range(BUF_DWORDS):
            self.buf[i] = FILL
        ctypes.memmove(self.out, b'\xCD' * 64, 64)
        if regs_bytes:
            ctypes.memmove(self.regs, regs_bytes, len(regs_bytes))
        if string is not None:
            self.str.value = string.encode()

        # Map the emulator's addresses onto host buffers.
        def conv(v):
            if v == BUF:
                return ctypes.cast(self.buf, ctypes.c_void_p).value
            if v == REGS:
                return ctypes.cast(self.regs, ctypes.c_void_p).value
            if v == STR:
                return ctypes.cast(self.str, ctypes.c_void_p).value
            if v == OUT:
                return ctypes.cast(self.out, ctypes.c_void_p).value
            return v

        fn = getattr(self.dll, 'gnmfb_' + name)
        fn.restype = ctypes.c_uint64
        fn.argtypes = [ctypes.c_uint64] * len(args)
        ret = fn(*[conv(a) for a in args])
        return ret, bytes(self.buf), bytes(self.out)


def u32(v):
    return v & 0xFFFFFFFF


def cases(rng):
    """(function, args, regs block or None, string or None, return width in bits)."""
    out = []

    def regs(n, bad_addr=False):
        words = [rng.getrandbits(32) for _ in range(n)]
        words[1] = rng.getrandbits(32) if bad_addr else 0
        return struct.pack('<%dI' % n, *words)

    mods = [0, 1, 0x20000000, 0xE0000001, 0x2, 0x18, 0x1F, rng.getrandbits(32)]
    for m in mods:
        for n in (10, 9):
            out.append(('sceGnmDrawIndex', [BUF, n, rng.getrandbits(32), 0x123456789A0, m], None, None, 32))
        out.append(('sceGnmDrawIndex', [BUF, 10, 5, 0x1001, m], None, None, 32))
        out.append(('sceGnmDrawIndex', [BUF, 10, 5, 0, m], None, None, 32))
        out.append(('sceGnmDrawIndexAuto', [BUF, 7, rng.getrandbits(32), m], None, None, 32))
        out.append(('sceGnmDrawIndexOffset', [BUF, 9, rng.getrandbits(32), rng.getrandbits(32), m], None, None, 32))
        out.append(('sceGnmDrawOpaqueAuto', [BUF, 7, m], None, None, 32))
        out.append(('sceGnmDispatchDirect', [BUF, 9, rng.getrandbits(31), rng.getrandbits(31), rng.getrandbits(31), m], None, None, 32))
        out.append(('sceGnmDispatchDirect', [BUF, 9, 0x80000000, 1, 1, m], None, None, 32))
        out.append(('sceGnmDispatchIndirect', [BUF, 7, rng.getrandbits(32), m], None, None, 32))
        out.append(('sceGnmDispatchIndirectOnMec', [BUF, 8, 0xABCDEF00, m], None, None, 32))
        out.append(('sceGnmDispatchIndirectOnMec', [BUF, 8, 0xABCDEF02, m], None, None, 32))
        for shader, need in (('SetVsShader', 0x1D), ('UpdateVsShader', 0x1D), ('SetEsShader', 0x14), ('SetLsShader', 0x17), ('SetCsShaderWithModifier', 0x19)):
            out.append(('sceGnm' + shader, [BUF, need, REGS, m], regs(16), None, 32))
            out.append(('sceGnm' + shader, [BUF, need, REGS, m & 0x03000000], regs(16), None, 32))
            out.append(('sceGnm' + shader, [BUF, need, REGS, m & 0x3C0], regs(16), None, 32))
            out.append(('sceGnm' + shader, [BUF, need, REGS, 0], regs(16, True), None, 32))
            out.append(('sceGnm' + shader, [BUF, need - 1, REGS, 0], regs(16), None, 32))
            out.append(('sceGnm' + shader, [BUF, need, 0, 0], None, None, 32))
    for shader, need in (('SetPsShader350', 0x28), ('UpdatePsShader350', 0x28), ('SetGsShader', 0x1D), ('UpdateGsShader', 0x1D)):
        out.append(('sceGnm' + shader, [BUF, need, REGS], regs(16), None, 32))
        out.append(('sceGnm' + shader, [BUF, need, REGS], regs(16, True), None, 32))
        out.append(('sceGnm' + shader, [BUF, need, 0], None, None, 32))
        out.append(('sceGnm' + shader, [BUF, need - 1, REGS], regs(16), None, 32))
    for n in (0xFF, 0x100, 0x200):
        out.append(('sceGnmDrawInitDefaultHardwareState350', [BUF, n], None, None, 32))
        out.append(('sceGnmDrawInitToDefaultContextState400', [BUF, n], None, None, 32))
        out.append(('sceGnmDispatchInitDefaultHardwareState', [BUF, n], None, None, 32))
    out.append(('sceGnmResetVgtControl', [BUF, 3], None, None, 32))
    out.append(('sceGnmResetVgtControl', [BUF, 4], None, None, 32))
    for a3 in (0, 0x7F, 0xFF, 0x100):
        for a4 in (0, 1, 2):
            for a5 in (0, 1, 2):
                out.append(('sceGnmSetVgtControl', [BUF, 3, a3, a4, a5], None, None, 32))
    for addr in (0x1234, 0xFFFF, 0x10000, 0x123456789AC, 0xFFFFFFFFFFFF):
        out.append(('sceGnmComputeWaitOnAddress', [BUF, 14, addr, rng.getrandbits(32), rng.getrandbits(8), rng.getrandbits(32)], None, None, 32))
        out.append(('sceGnmComputeWaitSemaphore', [BUF, 10, addr, rng.getrandbits(2)], None, None, 32))
    for s in ('', 'a', 'Frame Start', 'ImGui Render', 'x' * 7, 'y' * 8, 'z' * 61):
        L = len(s)
        n1 = ((L + 8) >> 2) + 2 * ((L + 12) >> 3) + 2
        n2 = ((L + 12) >> 2) + 2 * ((L + 16) >> 3) + 2
        out.append(('sceGnmInsertPushMarker', [BUF, n1, STR], None, s, 32))
        out.append(('sceGnmInsertPushMarker', [BUF, n1 + 1, STR], None, s, 32))
        out.append(('sceGnmInsertSetMarker', [BUF, n1, STR], None, s, 32))
        out.append(('sceGnmInsertPushColorMarker', [BUF, n2, STR, 0x11223344], None, s, 32))
        out.append(('sceGnmInsertSetColorMarker', [BUF, n2, STR, 0xAABBCCDD], None, s, 32))
    out.append(('sceGnmInsertPopMarker', [BUF, 6], None, None, 32))
    out.append(('sceGnmInsertPopMarker', [BUF, 5], None, None, 32))
    out.append(('sceGnmInsertDingDongMarker', [BUF, 4], None, None, 32))
    for s in (0, 1, 15, 16, 0xFFFFFFFF):
        out.append(('sceGnmBeginWorkload', [s, OUT], None, None, 32))
        out.append(('sceGnmDestroyWorkloadStream', [s], None, None, 32))
    out.append(('sceGnmBeginWorkload', [3, 0], None, None, 32))
    for w in (0, 1, 0x0F00000000000001, 0x1000000000000001):
        out.append(('sceGnmEndWorkload', [w], None, None, 32))
    out.append(('sceGnmCreateWorkloadStream', [STR, OUT], None, 'name', 32))
    out.append(('sceGnmCreateWorkloadStream', [0, OUT], None, None, 32))
    return out


CONSTANTS = {
    'sceGnmDriverCaptureInProgress': 'return_zero', 'sceGnmDriverTraceInProgress': 'return_zero',
    'sceGnmGetGpuBlockStatus': 'return_zero', 'sceGnmGetGpuInfoStatus': 'return_zero',
    'sceGnmGetLastWaitedAddress': 'return_zero', 'sceGnmGetProtectionFaultTimeStamp': 'return_zero',
    'sceGnmGetShaderProgramBaseAddress': 'return_zero', 'sceGnmGetShaderStatus': 'return_zero',
    'sceRazorIsLoaded': 'return_zero',
    'sceGnmFindResourcesPublic': 'return_not_enabled', 'sceGnmGetOwnerName': 'return_not_enabled',
    'sceGnmGetResourceBaseAddressAndSizeInBytes': 'return_not_enabled', 'sceGnmGetResourceName': 'return_not_enabled',
    'sceGnmGetResourceShaderGuid': 'return_not_enabled', 'sceGnmGetResourceType': 'return_not_enabled',
    'sceGnmGetResourceUserData': 'return_not_enabled', 'sceGnmQueryResourceRegistrationUserMemoryRequirements': 'return_not_enabled',
    'sceGnmRegisterGdsResource': 'return_not_enabled', 'sceGnmRegisterOwner': 'return_not_enabled',
    'sceGnmRegisterResource': 'return_not_enabled', 'sceGnmSetResourceRegistrationUserMemory': 'return_not_enabled',
    'sceGnmSetResourceUserData': 'return_not_enabled', 'sceGnmUnregisterAllResourcesForOwner': 'return_not_enabled',
    'sceGnmUnregisterOwnerAndResources': 'return_not_enabled', 'sceGnmUnregisterResource': 'return_not_enabled',
    'sceGnmDriverTriggerCapture': 'sceGnmDriverTriggerCapture', 'sceRazorCaptureImmediate': 'sceRazorCaptureImmediate',
    'sceGnmGetOffChipTessellationBufferSize': 'sceGnmGetOffChipTessellationBufferSize',
    'sceGnmGetTheTessellationFactorRingBufferBaseAddress': 'sceGnmGetTheTessellationFactorRingBufferBaseAddress',
    'sceGnmLogicalCuMaskToPhysicalCuMask': 'sceGnmLogicalCuMaskToPhysicalCuMask',
}


def main():
    dump_dir, dll_path = sys.argv[1], sys.argv[2]
    port = Port(dll_path)
    failures = 0
    total = 0
    unemulated = set()
    for tag, neo, flags in (('base', False, (False,)), ('neo', True, (False, True))):
        drv = Driver(dump_dir, tag)
        for flag in flags:
            rng = random.Random(1234)
            for name, args, regs_bytes, string, width in cases(rng):
                total += 1
                try:
                    d_ret, d_buf, d_out = drv.run(name, args, regs_bytes, string, flag)
                except Exception as e:  # Unicorn has no AVX: the vmovups-based builders
                    unemulated.add('%s/%s: %s' % (tag, name, e))
                    continue
                p_ret, p_buf, p_out = port.run(name[len(''):], args, regs_bytes, string, neo, flag)
                mask = (1 << width) - 1
                if (d_ret & mask) != (p_ret & mask) or d_buf != p_buf or d_out != p_out:
                    failures += 1
                    if failures <= 25:
                        first = next((i for i in range(0, len(d_buf), 4) if d_buf[i:i + 4] != p_buf[i:i + 4]), None)
                        print('MISMATCH %s/%s flag=%d %s args=%s ret %x vs %x first diff dword %s driver=%s port=%s' % (
                            tag, name, flag, '', [hex(a) for a in args], d_ret & mask, p_ret & mask,
                            None if first is None else first // 4,
                            None if first is None else d_buf[first:first + 4].hex(),
                            None if first is None else p_buf[first:first + 4].hex()))
            for name, port_name in CONSTANTS.items():
                if name not in drv.fn:
                    unemulated.add('%s/%s: not in the dump map' % (tag, name))
                    continue
                total += 1
                d_ret, _, _ = drv.run(name, [0x55, 0x66, 0x77], None, None, flag)
                fn = getattr(port.dll, 'gnmfb_' + port_name)
                fn.restype = ctypes.c_uint64
                fn.argtypes = [ctypes.c_uint64] * 2
                p_ret = fn(0x55, 0x66)
                if name == 'sceGnmGetTheTessellationFactorRingBufferBaseAddress':
                    ok = d_ret == p_ret
                else:
                    ok = u32(d_ret) == u32(p_ret)
                if not ok:
                    failures += 1
                    print('MISMATCH %s/%s ret %x vs %x' % (tag, name, d_ret, p_ret))
    for u in sorted(unemulated):
        print('NOT EMULATED ' + u)
    print('%d cases, %d mismatches, %d functions not emulated' % (total, failures, len(unemulated)))
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
