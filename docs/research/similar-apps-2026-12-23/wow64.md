# 32-bit Windows games on iOS: how Madeira and Playport do it, and what Diorama needs

Date: 2026-12-23. Reading and analysis only. Nothing downloaded was built or run; the phone and
 were not touched.

Marks: **[code]** read in source. **[claim]** stated by their documents, not checked by me.
**[test]** I ran `git apply` on a text copy of our tree; nothing was compiled. **[estimate]** my judgement.

Path roots:
- `S/` = src
- `S/wine-fork` = Madeira's Wine (11.4 base), `S/fex-fork` = its FEX, `S/playport/patches` = Playport (11.18+ base)
- `ours/` = ; "our Wine" = branch winios/apps in ours/vendor/wine (12.0-rc3)

## 0. Recommendation

1. Keep our design. It is the same scheme as theirs: a 4 GB window per 32-bit process, guest address = host address minus base.
2. Do not write steps W4 and W5 of ours/docs/m4/wow64.md by hand. Port Playport's `wine-pe` and `wine-unix` patches. They are LGPL-2.1+ and nearly all apply to our tree.
3. Keep wowbox64 and add a base register to its dynarec. FEX is not required.
4. Go for "32-bit window in the interpreter" first. It needs no dynarec work and can be shown on the Mac.

## 1. Their scheme

### 1.1 The window
| | Madeira | Playport |
|---|---|---|
| Base B | 4 GB-aligned; slots at 0x71_0000_0000 and 0x72_0000_0000, below Chromium's pools (0x74..0x7c) and FEX's own band (0x7c..0x80) | 0x70_3801_0000 in the documents I read; not 4 GB-aligned |
| Host to guest | subtraction | subtraction (truncation would be wrong) |
| Windows at once | table of 8 (`S/madeira/build/ntdll-unix/virtual_ios.c:10426-10428`) | one window per child, kept until its threads have gone (madeira-unix 0073) |
| Who knows B | `NtQueryInformationProcess(ProcessWineIosWowGuestBase = 1010)` (`S/wine-fork/include/winternl.h:2042`, answered in `build/ntdll-unix/process_ios.c:4591`) | host TEB32 address minus TEB32 `Tib.Self` |

- NULL stays NULL. Guest addresses below 0x110000 are not handed out (`virtual_ios.c:10881`). A guard page follows B + 4 GB. [code]
- Images, stacks and TEB/PEB pairs lie in the window. An image at B + its preferred base counts as not relocated, so fixed-base EXEs work. [code]
- KUSER_SHARED_DATA is mapped a second time, read-only, at B + 0x7ffe0000 (`virtual_ios.c:29399`). [code]

### 1.2 Where pointers are converted
- **Translator:** adds B to every guest memory access (section 3).
- **wow64.dll:** `guest_ptr32` / `host_ptr32` replace ULongToPtr / PtrToUlong (`S/wine-fork/dlls/wow64/wow64_private.h:42-100`). Calls on another process use that process's base (`virtual.c:157` onwards, `process.c:269,619,702`). [code]
- **Left as guest values:** thread start and parameter, APC function and context, completion keys, exception and code addresses. [code]
- **wow64win.dll:** atoms and integer resources must not get the base (`wow64win_private.h:55-140`). Window messages convert lparam only when the message carries a pointer (`user.c:3515`). [code]
- **Callbacks:** the callback stack is built at host address, its argument pointer stored as a guest value (`S/wine-fork/dlls/wow64/syscall.c`, Wow64KiUserCallbackDispatcher, about :1680). [code]
- **32-bit ntdll writes into the 64-bit PEB:** the NLS table pointers arrive as guest values. Madeira repairs them (`build/ntdll-unix/env_ios.c`, `ios_wow_fixup_peb64_ptrs`); Playport stops the write (wine-pe 0017). [code]
- **win32u:** the GDI handle table and DC_ATTR must be readable by 32-bit gdi32. Playport maps shared copies into each window (madeira-unix 0064-0066), because all its processes share one win32u. [code]
- **Unix libraries:** only the outer argument pointer is converted centrally. Each library converts nested pointers: ws2_32 (`S/wine-fork/dlls/ws2_32/unixlib.c:1246-1509`), sockets (`dlls/ntdll/unix/socket.c:115-139`), debug output. [code]

### 1.3 Graphics
- **Vulkan (Playport):** wine-unix 0011 is only 129 added lines. It redefines the pointer macros in winevulkan's private header, keeps handles raw, and tests "inside the window" instead of "below 4 GB". Mapped memory lands in the window through VK_EXT_map_memory_placed on KosmicKrisp. [code]
- **OpenGL (Playport):** wine-unix 0029, a large generated patch. [code]
- **Direct3D 9 (Madeira):** a 32-bit DXMT front end over a WoW64 table in winemetal; no 32-bit DXVK (`S/madeira/docs/DXVK.md:23,163`). [claim]

### 1.4 Results they report [claim]
- Portal 2 on the phone: menu 60 FPS capped and 119 uncapped, a test chamber at 59.6 FPS.
- Also named: Half-Life, Counter-Strike, Castle Crashers, Tomb Raider, The Witcher 2 (Playport), Terraria (Madeira).
- 32-bit OpenGL probe: 8.42 ms per frame against 8.40 ms for x86-64. Both sit at the 120 Hz limit, so this shows pacing, not cost.

## 2. Compared with ours

Same idea. ours/docs/m4/wow64.md section 3 describes the same window, and `hello32` passes on Mac and phone in the interpreter.

| Point | Ours | Consequence |
|---|---|---|
| Base | 4 GB-aligned, `host = B \| guest` | host to guest is plain truncation: simpler than Playport's |
| Small values | below 0x10000 and from 0xffff0000 are left alone | atoms and sentinels already handled in the helper |
| Unix side | each process has its own ntdll.so and win32u.so (ours/docs/m5/multiprocess.md section 3.1) | base, zero_bits and GDI tables are per process; most of Playport's madeira-unix window patches are unnecessary |

### 2.1 Outdated in our own document
- **0x70_0000_0000 is taken.** The JIT write alias lives there (ours/App/Runtime/wi_jit.h:67), and KUSER at 0x70_7ffe_0000 (include/wine/winios.h:28-43). The window needs another aligned base.
- **`WINE_WOW64_WINDOW` is an environment variable for the whole app.** It must become a value per slot, set when the main image turns out to be 32-bit.
- **Placement is first-fit upward** (`winios_map_data_area`, our virtual.c:2326). It can break up free 4 GB blocks, so windows must be reserved early.
- **"An x18-free register map must be made":** upstream Box64 now has one (section 3).

### 2.2 Do their patches fit 12.0-rc3? [test]
| Patch set | Result |
|---|---|
| Our own 7 wow64 patches on current winios/apps | 0 rejects |
| wine-pe 0016 (wow64.dll) | 6 of 84 hunks rejected |
| wine-pe 0018 (wow64win) | 1 of 44 rejected |
| wine-pe 0017, 0019, 0021, 0022, 0024, 0025, 0027, 0032, 0033, 0035, 0037 | clean |
| wine-unix 0010, 0011, 0012, 0013, 0030 | clean |
| wine-unix 0029 (OpenGL) | 4 of 1663 rejected |

- These were applied to our tree **without** our 7 patches. Ours and theirs both edit wow64.dll, so one conversion layer has to be chosen. I would take their call sites with our helper bodies (aligned base).
- Their code is under `#ifdef WINE_IOS`; ours uses `__WINIOS__`.
- wine-pe 0018 stops a process that reaches an unaudited win32u call. Useful during bring-up; decide later whether to keep it.

### 2.3 Licences (my reading, not legal advice)
- Playport's Wine patches: LGPL-2.1+ (`S/playport/docs/LICENSING.md:129`). Madeira's Wine fork: LGPL. Both match ours/patches/wine.
- madeira-unix, and Madeira's and Playport's FEX changes: GPL-3.0-or-later (`LICENSING.md:99,103`). Our repository is GPL-3, but our Wine patches are LGPL and our Box64 patches MIT. Copying would change that, so use those parts for ideas only.

## 3. The translator

### 3.1 FEX's method [code]
- B is pinned in x19, with x24 as a temporary (`S/fex-fork`, Arm64Emitter.h:127-139).
- An access becomes `[x19, wEA, uxtw]`: no extra instruction without a displacement, one with (`JIT/MemoryOps.cpp:585-692`).
- The displacement must be added first and the sum cut to 32 bits afterwards. Otherwise negative offsets and wrap-around at 4 GB go wrong.
- Before this, Playport caught low accesses as faults: 18.78 million, 97.8 % from push, pop, call and ret. Afterwards: 3. [claim]

### 3.2 wowbox64 can do the same
- 32-bit code never uses guest R8-R15, so x19-x25 are free for the base and a temporary. No register pressure.
- The x18-free map exists: guest R8 moves to x9 under `WOA && WOW64` (ours/build/box64-ios-wow64/src/src/dynarec/arm64/arm64_mapping.h:9-13). The x18 loads in arm64_epilog.S and arm64_next.S are skipped when WOA is defined.
- Work points:
  - `geted()` and `geted16()` in dynarec_arm64_helper.c (:28, :252), about 400 call sites. They return a register plus a fixed offset, so the offset must be folded in before the 32-bit cut.
  - PUSH and POP macros (arm64_emitter.h:324-339, 84 uses): their pre- and post-indexed forms cannot take a base register.
  - String operations, instruction fetch and self-modifying-code protection.
  - Fault addresses and register state in wowbox64.c:468.
  - Dual-mapped JIT memory: the WiniOS allocator in os_wine.c is compiled only for BOX64EC.
  - An `#error` for WINIOS without BOX64EC in arm64_mapping.h.

### 3.3 Speed
- No one has measured the cost of the base register: Madeira's text says "No frame time has been measured".
- Our document guesses 5-15 % on memory-heavy code. FEX's instruction counts are compatible with that. [estimate]
- A separate cost: every 32-bit Wine DLL is x86 code and is translated too. In our x64 setup those DLLs are native ARM64EC.
- The interpreter runs at about 1 % of native on CPU-bound code (ours/docs/perf/results.md:55). Good for proving windows, not for games.

## 4. How many processes, and Steam

Each 32-bit process needs one free, aligned 4 GB block. The app has 64 GB in total. Free space is from ours/docs/m5/steam.md sections 9-11; the counts are my estimates.

| Situation | Free | 32-bit processes |
|---|---|---|
| Steam with its web helper | 3.6-5.8 GB | 0 or 1, not dependable |
| Web helper trimmed | about 29 GB | 2-4 |
| Web helper ended while a game runs | 34-38 GB | 2-4 realistic, 6-8 in theory |

Slots are a second limit: 3 by default, 6 for Steam.

- **SteamService.exe:** fails today because it must load at 0x400000. A window solves that, since each has its own 0x400000. It also needs services.exe, which is our open item MP-5. Madeira's code comments describe Valve's service running in a window, and once taking the only window before the game (`virtual_ios.c:10508-10520`). So reserve the game's window first.
- **SteamSetup.exe:** same load problem, so a window removes the known blocker. I found no evidence that either project has run it.
- **Small helpers (gldriverquery and similar):** would load, but are optional and each costs 4 GB while it runs.

## 5. Step plan

Effort is in developer-days on the scale of ours/docs/m4/wow64.md. All are estimates. For comparison, Playport's history shows about two calendar days for its Wine side, with FEX's window support already there.

| # | Step | Effort | Where testable |
|---|---|---|---|
| 1 | Rebase our wow64 branch. Aligned window per slot chosen at child creation, second KUSER mapping, early reservation | 1-2 | Mac |
| 2 | Port wine-pe 0016-0037 onto our helper. Confirm GDI table and DC_ATTR land in the window. **Milestone: a 32-bit MessageBox and a simple 32-bit window, interpreter** | 3-5 | Mac (tests/mp-app with the phone's display driver), then phone |
| 3 | Unix libraries: sockets, resolver, audio, winevulkan. Vulkan mapped memory with MoltenVK | 3-6 | Mac |
| 4 | 32-bit dynarec: dual-mapped JIT, base in x19, push/pop, strings, code protection on 16 KB pages, exceptions; coverage test of every memory form | 10-15 | Mostly Mac; final check on the phone |
| 5 | App: stage i386 DLLs, syswow64 in the prefix template, accept PE32 in PEInfo, 32-bit DXVK. **Milestone: first 32-bit game** | 3-5 | Mac, then phone |
| 6 | Steam: services.exe, SteamService, window reserved for the game, clean teardown | about 5, after MP-5 | Phone |

Total about 5-8 weeks with testing, against 6-9 in our document. The saving is in Wine; the dynarec is unchanged.

**Step 3, open point.** MoltenVK's guide lists VK_EXT_external_memory_host but not VK_EXT_map_memory_placed (ours/vendor/MoltenVK/Docs/MoltenVK_Runtime_UserGuide.md). Wine has a fallback for that case (our win32u/vulkan.c:200-232, 522-530, 966). It allocates with zero_bits, so memory should land in the window. The "does not fit 32-bit pointer" check in the map function must become an in-window check, or every mapping fails.

**Biggest risk:** step 4. Self-modifying code and exceptions on 16 KB pages, then speed, because the Wine DLLs are translated as well.
**Second risk:** a free aligned 4 GB block next to Chromium.

**Traps they hit**
- Rounding a commit's reported base to 16 KB broke unpacker stubs in The Witcher 2 and Isaac; report 4 KB pages (madeira-unix 0287). I did not check ours.
- Decommitting one 4 KB page must not destroy live neighbours in the same 16 KB page (madeira-unix 0107).
- If anything creates `Wow6432Node`, later 32-bit registry lookups fail in a prefix without a full 32-bit view (wine-unix 0030). A template with a proper syswow64 may avoid this.

## 6. Smaller fixes that may help our 64-bit side

I read the descriptions, not every diff. "Clean" means it applies to our tree; it does not mean we have the bug.
Files are in S/playport/patches.

**Worth taking first**
| Patch | What | Applies |
|---|---|---|
| wine-unix 0004 | winevulkan: unterminated pNext chain; vkd3d-proton crashed at D3D12 device creation | clean |
| wine-unix 0025 | win32u: use the KHR entry point for placed-memory properties. Sits in a zero_bits path, so mainly for 32-bit | clean |
| wine-unix 0038 | server: job termination used a freed list entry; the assert ends the whole app | clean |
| wine-unix 0043 | correct CPU topology from performance levels (iPhone listed non-existent processors) | clean |
| wine-unix 0014 | skip a server request when the cursor is unchanged | clean |
| wine-unix 0208, 0209 | cached directory listings for case-insensitive lookups (Borderlands 2 DLC scan took about 100 s) | 0208 clean, 0209 not alone |
| wine-unix 0040, 0041 | SMBIOS block length; one-byte overflow in an IOKit string | clean |

**Check whether we have the problem**
| Patch | What | Applies |
|---|---|---|
| wine-pe 0026 | game loads its own XInput DLL by full path and misses the controller | no |
| wine-pe 0034 | a game's own ucrtbase.dll gets loaded by the translator | no |
| wine-pe 0051 | process heap's first region too small; RDR2 read past it | no |
| wine-pe 0060 | x64 KiUserExceptionDispatcher hook (World of Warcraft) | no |
| wine-pe 0065 | missing API set for MiniDump functions (DIRT 5) | no |
| wine-unix 0018 | pending system APCs when polling a completion port with zero timeout | clean |
| wine-unix 0036 | server kept a stale thread context between suspensions (Mono and Unity GC) | no |
| wine-unix 0024 | battery query with NULL values crashed Among Us | no |

"No" means the patch does not apply on its own; many depend on earlier Playport patches.
Not relevant to us: wine-unix 0027, 0032 and 0207, which exist because Playport's processes share one win32u.

## 7. Not verified
- Any speed or game result of theirs; no frame-time cost of a base register is published.
- That the ported patches compile or run on 12.0-rc3. Only text application was tested, and not together with our own 7 patches.
- MoltenVK importing window memory for every memory type 32-bit DXVK asks for.
- Whether GDI table and DC_ATTR really land in our window on the phone (they are allocated with zero_bits in our win32u: gdiobj.c:568, dc.c:114).
- SteamSetup.exe in either project. SteamService.exe in Madeira is known only from comments and documents.
- Madeira's 32-bit DXMT path, which I did not trace.
- Whether our commit path has the 16 KB rounding trap.
- Result of Playport's custom x18 ABI probe (evidence file 2026-11-01), which I did not read.
