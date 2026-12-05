#!/bin/sh
# 构建交互式 initramfs：busybox + 三个网卡模块 + telnetd。
#
# 素材来源（固件 rootfs，版本必须与 kexec 的 Image-diag 一致）：
#   sq/bin/busybox
#   sq/lib/libc.so  sq/lib/libgcc_s.so.1  sq/lib/ld-musl-aarch64.so.1 -> libc.so
#   sq/lib/modules/<ver>/npu.ko npu-pon.ko zx279133-ge.ko
#
# 用法：
#   sh build-busybox.sh <固件解包目录> [内核版本]
# 例：
#   sh build-busybox.sh /mnt/d/tmp/fwroot/sq 7.3.7
#
# 产物：out/initramfs-busybox.cpio（newc 未压缩，约 1.9 MB）
set -eu

SQ=${1:?用法: sh build-busybox.sh <rootfs 解包目录> [内核版本]}
KVER=${2:-7.3.7}
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
R=$(mktemp -d)
trap 'rm -rf "$R"' EXIT

mkdir -p "$R/bin" "$R/lib/modules" "$R/proc" "$R/sys" "$R/dev" "$R/tmp"

cp "$SQ/bin/busybox"            "$R/bin/"
cp "$SQ/lib/libc.so"            "$R/lib/"
cp "$SQ/lib/libgcc_s.so.1"      "$R/lib/"
ln -sf libc.so                  "$R/lib/ld-musl-aarch64.so.1"

for m in npu.ko npu-pon.ko zx279133-ge.ko; do
    cp "$SQ/lib/modules/$KVER/$m" "$R/lib/modules/"
done

cp "$HERE/initramfs-busybox/init" "$R/init"
chmod 755 "$R/init" "$R/bin/busybox"

( cd "$R" && find . -print0 | cpio --null -o -H newc --owner=0:0 2>/dev/null ) \
    > "$HERE/out/initramfs-busybox.cpio"

ls -l "$HERE/out/initramfs-busybox.cpio"
