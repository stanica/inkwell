#!/bin/sh
# Builds zsmalloc-360278.ko and zram-360278.ko for the Paperwhite 4's firmware
# 5.12.4: compressed swap in memory, so that Firefox has room for a second
# heavy page. Amazon's kernel can load modules but comes without these. The
# sources are the kernel's own, as Amazon publishes them, unchanged, under the
# GPL, version 2 (zram also under BSD). Only the Makefile is ours.
# Usage: build.sh WORK_FOLDER     (x86-64 Linux with make, clang, bc and perl)
#
# config-360278 is that Kindle's own /proc/config.gz. Module.symvers has the
# checksums of the kernel functions the drivers use, read from that kernel.
# They refuse to load in any kernel where these, or its version, are different.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
mkdir -p "$1"; cd "$1"; WORK=$(pwd)
get() { # URL SHA256 FILE
    [ -f "$3" ] || curl -fL -o "$3" "$1"
    echo "$2  $3" | sha256sum -c -
}
get https://kindledownloads.s3.amazonaws.com/Kindle_src_5.12.4_3602780042.tar.gz 47df7fc04b348e1d9b0df83296025874376ccc5f9f7227d580bd4d606347e85a src.tar.gz
get https://mirrors.edge.kernel.org/pub/tools/crosstool/files/bin/x86_64/4.9.4/x86_64-gcc-4.9.4-nolibc-arm-linux-gnueabi.tar.xz df4bbafb808f6d55dbcb983904193a54a90825153a355e74717fff9a30161630 tc.tar.xz
[ -d linux ] || { mkdir linux; tar -xOzf src.tar.gz Kindle_src_5.12.3_3581490036/gplrelease/linux-4.1.15.tar.gz | tar -xz -C linux; }
[ -d tc ] || { mkdir tc; tar -xJf tc.tar.xz -C tc --strip-components=2; }
CC4="$WORK/tc/bin/arm-linux-gnueabi-" # its cc1 needs libmpc.so.3, libmpfr.so.4 and libgmp.so.10
mkdir -p linux/out zram # inside linux, so that no path of this computer ends up in the files
cp "$HERE"/*.c "$HERE"/*.h "$HERE/Makefile" zram/
cp "$HERE/config-360278" linux/out/.config
run() { make -C linux O="$WORK/linux/out" ARCH=arm CROSS_COMPILE="$CC4" HOSTCC=clang HOSTCFLAGS="-O2 -fcommon -w" "$@"; }
run olddefconfig
run -j"$(nproc)" modules_prepare
cp "$HERE/Module.symvers" linux/out/Module.symvers
run M="$WORK/zram" modules
# The ID in each file comes from the folder it is built in, unless it is given.
finish() { # NAME ID
    "${CC4}ld" -EL -r -T linux/scripts/module-common.lds --build-id=0x$2 -o zram/$1.ko zram/$1.o zram/$1.mod.o
    "${CC4}strip" --strip-debug zram/$1.ko
    cp zram/$1.ko $1-360278.ko
    sha256sum $1-360278.ko
}
finish zsmalloc 4dd29d05f94b9bf44fc833649fa8ff012ed615c2
finish zram c1f347b729ac8f3cfe59af22f23c5ae185cb7619
