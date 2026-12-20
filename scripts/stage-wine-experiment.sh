#!/bin/bash
# TEMPORARY / EXPERIMENT: re-links build/wine-runtime's ntdll.so from build/wine-ios's objects
# with two local Wine fixes that agent A owns (docs/m2/first-device-run.md §5), so device runs
# get past them until they land in vendor/wine winios/m2-integrate:
#   1. virtual.c: KUSER_SHARED_DATA at 0x70_7ffe_0000 (0x7_fffe_0000 is inside iOS 27's dyld
#      shared region). Unix side only: the PE side still has 0x7fffe0000 compiled in.
#   2. env.c: accept STATUS_IMAGE_NOT_AT_BASE for the main exe (the server's ASLR address for
#      EXEs, 0x7ff6_0000_0000+, can't be mapped on iOS, so every dynamic-base EXE is relocated).
# vendor/ is only read. Run after scripts/stage-wine-runtime.sh; delete once A ships the fixes.
set -e
cd "$(dirname "$0")/.."
E=build/ntdll-exp; rm -rf $E; mkdir -p $E/obj
cp build/wine-ios/dlls/ntdll/unix/*.o $E/obj/
grep -q "0x7fffe0000ull" vendor/wine/include/wine/winios.h || { echo "winios.h USD changed upstream; experiment not needed"; }
sed 's|struct _KUSER_SHARED_DATA \*user_shared_data = (void \*)WINE_USER_SHARED_DATA_ADDRESS;|struct _KUSER_SHARED_DATA *user_shared_data = (void *)0x707ffe0000ull; /* WINIOS EXPERIMENT */|' vendor/wine/dlls/ntdll/unix/virtual.c > $E/virtual.c
grep -q "WINIOS EXPERIMENT" $E/virtual.c
sed 's|    status = load_main_exe( &nt_name, 0 );|    status = load_main_exe( \&nt_name, 0 ); if (status == STATUS_IMAGE_NOT_AT_BASE) status = STATUS_SUCCESS; /* WINIOS EXPERIMENT */|' vendor/wine/dlls/ntdll/unix/env.c > $E/env.c
grep -q "WINIOS EXPERIMENT" $E/env.c
python3 - <<'PY'
import json, shlex, subprocess, sys
wb='/Users/aarav/winios/build/wine-ios'; E='/Users/aarav/winios/build/ntdll-exp'
for f in ("virtual", "env"):
    c=[c for c in json.load(open(wb+'/compile_commands.json')) if c['file'].endswith('ntdll/unix/%s.c' % f)][-1]
    cmd=c['command'].replace('${bindir}','/usr/local/bin').replace('${libdir}','/usr/local/lib').replace('${datadir}','/usr/local/share').replace('${system_dllpath}','')
    a=shlex.split(cmd); a=[E+'/%s.c' % f if x==c['file'] else x for x in a]
    a[a.index('-o')+1]=E+'/obj/%s.o' % f; a.append('-I/Users/aarav/winios/vendor/wine/dlls/ntdll/unix')
    r=subprocess.run(a,cwd=wb,capture_output=True,text=True)
    if r.returncode: print(r.stderr[-1500:]); sys.exit(1)
PY
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
xcrun --sdk iphoneos clang -target arm64-apple-ios27.0 -isysroot $SDK -o $E/ntdll.so -dynamiclib -install_name @rpath/ntdll.so -Wl,-rpath,@loader_path/ $E/obj/*.o -framework CoreFoundation
cp $E/ntdll.so build/wine-runtime/wine/lib/wine/aarch64-unix/ntdll.so
echo "EXPERIMENT: ntdll.so = build/ntdll-exp (USD 0x707ffe0000)" >> build/wine-runtime/MANIFEST.txt
echo "experimental ntdll.so staged"
