#!/bin/sh
# Builds uhid-360278.ko, the driver that lets BlueZ hand low-energy keyboards
# to the kernel, for the Paperwhite 4's firmware 5.12.4. Amazon's kernel can
# load modules but comes without this one. uhid.c is the kernel's own, as
# Amazon publishes it, unchanged, under the GPL, version 2 or later.
# Usage: build.sh WORK_FOLDER     (x86-64 Linux with make, clang, bc and perl)
#
# config-360278 is that Kindle's own /proc/config.gz. Module.symvers has the
# checksums of the kernel functions the driver uses, read from that kernel. It
# refuses to load in any kernel where they, or its version, are different.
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
mkdir -p out uhid
cp "$HERE/uhid.c" uhid/ && echo 'obj-m := uhid.o' > uhid/Makefile
cp "$HERE/config-360278" out/.config
run() { make -C linux O="$WORK/out" ARCH=arm CROSS_COMPILE="$CC4" HOSTCC=clang HOSTCFLAGS="-O2 -fcommon -w" "$@"; }
run olddefconfig
run -j"$(nproc)" modules_prepare
cp "$HERE/Module.symvers" out/Module.symvers
# The ID in the file comes from the folder it is built in, unless it is given.
run M="$WORK/uhid" LDFLAGS_BUILD_ID=--build-id=0x8e098bc2184af2e7a13ca1aaf4cfd6affaf879d7 modules
"${CC4}strip" --strip-debug uhid/uhid.ko
cp uhid/uhid.ko uhid-360278.ko
sha256sum uhid-360278.ko
