# Box64 x86-64 CPU core (interpreter + ARM64 dynarec) as a static library for iOS.
# Driven by scripts/build-box64-ios.sh (which passes BOX64_ROOT and the source lists
# extracted from Box64's own CMakeLists.txt). Deliberately excludes the ELF loader,
# library wrapping (src/wrapped*), box32 and the Linux syscall/signal emulation.
cmake_minimum_required(VERSION 3.20)
project(box64core C ASM)

if(NOT BOX64_ROOT OR NOT INTERPRETER_STR OR NOT DYNAREC_PASS_STR)
  message(FATAL_ERROR "run via scripts/build-box64-ios.sh")
endif()
string(REPLACE "," ";" INTERPRETER  "${INTERPRETER_STR}")
string(REPLACE "," ";" DYNAREC_PASS "${DYNAREC_PASS_STR}")
set(R "${BOX64_ROOT}")

set(CORE_SRC
  # CPU state, helpers, memory tracking
  ${R}/src/custommem.c
  ${R}/src/emu/x64emu.c
  ${R}/src/emu/x64compstrings.c
  ${R}/src/emu/x64primop.c
  ${R}/src/emu/x64shaext.c
  ${R}/src/emu/x64run_private.c
  ${R}/src/emu/x87emu_private.c
  ${R}/src/emu/x64test.c
  ${R}/src/emu/x64trace.c
  # "os" layer: Linux flavour (the iOS port would add an os_darwin.c next to these)
  ${R}/src/os/os_linux.c
  ${R}/src/os/backtrace.c
  ${R}/src/os/my_cpuid.c
  ${R}/src/os/sysinfo.c
  ${R}/src/os/freq_linux.c
  ${R}/src/os/hostext_linux.c
  ${R}/src/os/hostext_common.c
  ${R}/src/os/random_linux.c
  ${R}/src/os/perfmap.c
  ${R}/src/os/symbolfuncs_linux.c
  ${R}/src/os/emit_signals_linux.c
  ${R}/src/tools/env.c
  ${R}/src/tools/alternate.c
  ${R}/src/tools/cpumask.c
  ${R}/src/tools/bitutils.c
  ${R}/src/tools/rbtree.c
  ${R}/src/tools/volatile_fences.c
  ${R}/src/tools/tbb.c
  # dynarec (arch-independent + arm64)
  ${R}/src/dynarec/dynarec.c
  ${R}/src/dynarec/dynablock.c
  ${R}/src/dynarec/dynarec_native.c
  ${R}/src/dynarec/dynarec_native_functions.c
  ${R}/src/dynarec/dynacache_reloc.c
  ${R}/src/dynarec/dynacache_compress.c
  ${R}/src/dynarec/arm64/dynarec_arm64_functions.c
  ${R}/src/dynarec/arm64/dynarec_arm64_arch.c
  ${R}/src/dynarec/arm64/arm64_immenc.c
  ${R}/src/dynarec/arm64/arm64_printer.c
  ${R}/src/dynarec/arm64/dynarec_arm64_jmpnext.c
  ${R}/src/dynarec/arm64/dynarec_arm64_consts.c
  ${R}/src/dynarec/arm64/updateflags_arm64.c
)
set(CORE_ASM
  ${R}/src/dynarec/arm64/arm64_prolog.S
  ${R}/src/dynarec/arm64/arm64_epilog.S
  ${R}/src/dynarec/arm64/arm64_next.S
  ${R}/src/dynarec/arm64/arm64_lock.S
)

add_library(box64core STATIC ${CORE_SRC} ${CORE_ASM} ${INTERPRETER})
set(TARGETS box64core)
foreach(STEP RANGE 3)
  add_library(box64core_pass${STEP} OBJECT ${DYNAREC_PASS})
  target_compile_definitions(box64core_pass${STEP} PRIVATE STEP=${STEP})
  target_sources(box64core PRIVATE $<TARGET_OBJECTS:box64core_pass${STEP}>)
  list(APPEND TARGETS box64core_pass${STEP})
endforeach()
add_library(box64core_testinterp OBJECT ${INTERPRETER})
target_compile_definitions(box64core_testinterp PRIVATE TEST_INTERPRETER)
target_sources(box64core PRIVATE $<TARGET_OBJECTS:box64core_testinterp>)
list(APPEND TARGETS box64core_testinterp)

foreach(t ${TARGETS})
  target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/compat ${R}/src/include ${R}/src ${R}/src/dynarec/arm64)
  # Same defines a Linux ARM64 build (-DARM64=ON -DARM_DYNAREC=ON) uses, minus BOX32.
  target_compile_definitions(${t} PRIVATE ARM64 DYNAREC _GNU_SOURCE WINIOS=1 _XOPEN_SOURCE=700 _DARWIN_C_SOURCE)
  target_compile_options(${t} PRIVATE -fno-common -fPIC -Wno-everything -ferror-limit=20
                         "$<$<COMPILE_LANGUAGE:C>:SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/compat/darwin_compat.h>")
endforeach()
set_target_properties(box64core PROPERTIES OUTPUT_NAME box64core)
