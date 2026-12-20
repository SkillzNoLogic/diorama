// Symbols referenced by dynarec_arm64_helper.c (STEP 3) that the KUSER paths of geted()
// never reach: abort if one is ever called. No Box64 headers here (signatures differ).
#include <stdio.h>
#include <stdlib.h>
#define STUB(n) void n(void) { fprintf(stderr, "unexpected call to " #n "\n"); abort(); }
STUB(AddRelocTable64Addr) STUB(AddRelocTable64Const) STUB(AddRelocTable64JmpTbl)
STUB(PrintfFtrace) STUB(Table64) STUB(addLockAddress) STUB(isLockAddress)
STUB(avx_mark_zero) STUB(avx_mark_zero_reset) STUB(is_avx_zero) STUB(is_avx_zero_unset)
STUB(fpu_free_reg) STUB(fpu_get_reg_emm) STUB(fpu_get_reg_x87) STUB(fpu_get_reg_xmm)
STUB(fpu_get_scratch) STUB(fpu_reset_reg) STUB(getCacheName) STUB(getConst)
STUB(getJumpTableAddress64) STUB(neoncacheUnwind) STUB(neoncache_get_current_st)
STUB(neoncache_get_current_st_f) STUB(neoncache_get_st) STUB(print_opcode) STUB(flag2native)
char box64env[8192];
char cpuext[256];
