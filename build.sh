#!/bin/sh
# Cross-build emmc7.sys (x64 + x86) on Linux with clang + lld-link (no WDK needed)
set -e
cd "$(dirname "$0")"
rm -rf out out86
mkdir -p out out86
llvm-dlltool -m i386:x86-64 -d storport.def -l out/storport.lib
llvm-dlltool -m i386 -k -d storport86.def -l out86/storport.lib
CFLAGS="-c -O2 -ffreestanding -fno-builtin -fno-stack-protector -mgeneral-regs-only -fms-extensions -Wall -Wextra -Wno-unused-parameter -Werror"
build() {  # $1 = variant name, $2 = extra defines
  mkdir -p out/$1 out86/$1
  clang --target=x86_64-pc-windows-msvc $CFLAGS -fasynchronous-unwind-tables $2 -o out/$1/emmc7.obj emmc7.c
  lld-link /nologo /driver /subsystem:native,6.01 /entry:DriverEntry /nodefaultlib \
        /machine:x64 /release /opt:ref /incremental:no /dynamicbase /highentropyva:no /tsaware:no /base:0x10000 \
        /out:out/$1/emmc7.sys out/$1/emmc7.obj out/storport.lib
  # x86: Storport and miniport callbacks are stdcall (WDK builds x86 drivers with /Gz) -> -mrtd
  clang --target=i686-pc-windows-msvc -mrtd $CFLAGS $2 -o out86/$1/emmc7.obj emmc7.c
  lld-link /nologo /driver /subsystem:native,5.01 /entry:DriverEntry /nodefaultlib \
        /machine:x86 /release /opt:ref /incremental:no /dynamicbase /nxcompat /tsaware:no /safeseh:no /base:0x10000 \
        /out:out86/$1/emmc7.sys out86/$1/emmc7.obj out86/storport.lib
  rm -f out/$1/emmc7.obj out86/$1/emmc7.obj
}
build readwrite        "-DEMMC7_READ_ONLY=0"
build readwrite-slow   "-DEMMC7_READ_ONLY=0 -DEMMC7_BUS_WIDTH=4 -DEMMC7_HIGH_SPEED=0"
build readonly         "-DEMMC7_READ_ONLY=1"
build readwrite-polled "-DEMMC7_READ_ONLY=0 -DEMMC7_FORCE_POLLED=1"
# test-sign the x64 builds (x86 Windows 7 does not require signed drivers)
python3 sign.py cert out/readonly/emmc7.sys out/readwrite/emmc7.sys out/readwrite-slow/emmc7.sys out/readwrite-polled/emmc7.sys
cp cert/emmc7-test.cer out/
