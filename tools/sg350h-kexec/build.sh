#!/bin/sh
# 交叉编译 init 与 fdtpatch（静态 aarch64 musl）。PC 上不需要 OpenWrt 工具链：
# zig 自带 libc，目标机是 musl（ImmortalWrt）也能跑。
#
#   wsl -e sh -lc 'cd /mnt/d/.../tools/sg350h-kexec && sh build.sh'
#   CROSS_COMPILE=aarch64-openwrt-linux-musl- sh build.sh     # 有 OpenWrt 工具链时
set -eu
cd "$(dirname "$0")"
ZIG=${ZIG:-$HOME/zig0141/zig}
CC="${CROSS_COMPILE:+${CROSS_COMPILE}gcc}"
for src in init fdtpatch kprobe; do
        if [ -n "$CC" ]; then
                "$CC" -static -Os -s -Wall -o "$src" "$src.c"
        else
                "$ZIG" cc -target aarch64-linux-musl -static -Os -s -Wall -o "$src" "$src.c"
        fi
        echo "$src: $(wc -c <"$src") 字节"
done
