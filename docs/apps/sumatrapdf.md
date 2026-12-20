# SumatraPDF on WiniOS

SumatraPDF 3.5.2 64-bit portable (one exe, `build/apps/sumatra`, not in git). Everything it imports
is in `scripts/dll-sets/apps.txt`.

```sh
scripts/device-jit-test.sh $U $B --no-debugger -run-bottle=tools -import-from-documents=SumatraPDF.exe \
  '-run-exe=Programs\SumatraPDF\SumatraPDF.exe' '-run-args=D:\test.pdf' -run-screen=fit -wine-shot=10
```

2026-12-21, no debugger (interpreter): opens a one-page PDF from `D:` and draws it (text and
filled shapes) with its tab bar and toolbar. Log: `DPI context 0x22 not implemented` fixmes.
Seen: a small black square at the left end of its custom title bar. Not tried: a large PDF
(rendering is the program's own x86-64 code, so it will be slow without JIT).

## 32-bit programs

The 7-Zip installer from 7-zip.org named `-x64.exe` is itself a 32-bit program. Importing it
gives `can't start: 32-bit programs aren't supported yet. Look for a 64-bit (x64) version.`
Many installers are 32-bit even for 64-bit software; see `docs/IDEAS.md` section 4.
