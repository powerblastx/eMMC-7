#!/bin/sh
# Cross-build emmc7.sys on Linux with clang + lld-link (no WDK needed)
set -e
cd "$(dirname "$0")"
mkdir -p out
llvm-dlltool -m i386:x86-64 -d storport.def -l out/storport.lib
build() {  # $1 = variant name, $2 = extra defines
  mkdir -p out/$1
  clang --target=x86_64-pc-windows-msvc -c -O2 -ffreestanding -fno-builtin \
        -fno-stack-protector -mgeneral-regs-only -fms-extensions -fasynchronous-unwind-tables \
        -Wall -Wextra -Wno-unused-parameter -Werror $2 \
        -o out/$1/emmc7.obj emmc7.c
  lld-link /nologo /driver /subsystem:native,6.01 /entry:DriverEntry /nodefaultlib \
        /machine:x64 /release /opt:ref /incremental:no /dynamicbase /highentropyva:no /tsaware:no /base:0x10000 \
        /out:out/$1/emmc7.sys out/$1/emmc7.obj out/storport.lib
}
build readwrite      "-DEMMC7_READ_ONLY=0"
build readwrite-slow "-DEMMC7_READ_ONLY=0 -DEMMC7_BUS_WIDTH=4 -DEMMC7_HIGH_SPEED=0"
build readonly       "-DEMMC7_READ_ONLY=1"
build readwrite-polled "-DEMMC7_READ_ONLY=0 -DEMMC7_FORCE_POLLED=1"
# test-sign both variants (certificate is created once in ./cert)
python3 sign.py cert out/readonly/emmc7.sys out/readwrite/emmc7.sys out/readwrite-slow/emmc7.sys out/readwrite-polled/emmc7.sys
for v in readonly readwrite readwrite-slow readwrite-polled; do cp emmc7.inf out/$v/; rm -f out/$v/emmc7.obj; done
cp cert/emmc7-test.cer out/
