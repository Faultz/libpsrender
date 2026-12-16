#pragma once

#ifdef __cplusplus
extern "C" {
#endif

	int sceUserServiceGetForegroundUser(int* user);
#if !_SCE_TARGET_OS_PROSPERO
    int32_t
    sceVideoOutConfigureOutput(const int32_t                   handle,
        const uint64_t                  mode,
        const void* pOptions,
        void* pReserved,
        uint64_t                        reserved);
#endif
#ifdef __cplusplus
}
#endif