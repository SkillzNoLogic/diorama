/* WiniOS compat: Darwin has no <elf.h>. Box64's CPU core only needs the basic ELF
 * integer types through include/elfloader.h (the ELF loader itself is not built). */
#ifndef WINIOS_COMPAT_ELF_H
#define WINIOS_COMPAT_ELF_H
#include <stdint.h>
typedef uint16_t Elf32_Half;  typedef uint16_t Elf64_Half;
typedef uint32_t Elf32_Word;  typedef uint32_t Elf64_Word;
typedef int32_t  Elf32_Sword; typedef int32_t  Elf64_Sword;
typedef uint64_t Elf32_Xword; typedef uint64_t Elf64_Xword;
typedef uint32_t Elf32_Addr;  typedef uint64_t Elf64_Addr;
typedef uint32_t Elf32_Off;   typedef uint64_t Elf64_Off;
#endif
