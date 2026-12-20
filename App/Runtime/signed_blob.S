// A 32 KB, 16 KB-aligned blob of code inside the app's *signed* __TEXT segment.
// Used to test whether signed code pages can be remapped elsewhere and still run
// (idea: ship Wine's ARM64 DLL code as signed pages, no debugger priming needed).
.section __TEXT,__winios_blob,regular,pure_instructions
.p2align 14
.globl _wi_signed_blob
_wi_signed_blob:
    // page 0 @ +0: return 77
    mov     w0, #77
    ret
    .space  16384 - 8, 0
    // page 1 @ +16384: load a 32-bit value from the page right after the blob
    // (+32768, i.e. +16384 from here), PE-style PC-relative data access.
    adr     x1, . + 16384
    ldr     w0, [x1]
    ret
    .space  16384 - 12, 0
.globl _wi_signed_blob_end
_wi_signed_blob_end:
