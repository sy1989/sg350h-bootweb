#!/usr/bin/env python3
"""在原厂 SG350H 的 U-Boot env 备份上改 bootcmd（离线，供 Linux 下 nandwrite 回写）。

背景（来自 360原厂备份/mtd1_boot.bin 实测）：
  - env 在 NAND 0x180000，长度 0x80000(512 KiB)，只有一份，没有冗余副本；
  - 前 4 字节是小端 CRC32，覆盖后 0x7FFFC 字节；
  - 正文是 NUL 分隔的 "k=v"，正文之后全部填 0x00。

用法：
  # 1) 设备上导出（读 mtd 是安全的，会过 ECC）
  #    dd if=/dev/mtd1 of=/tmp/env.bin bs=131072 skip=12 count=4
  #    # 或 nanddump -s 0x180000 -l 0x80000 -f /tmp/env.bin /dev/mtd1
  # 2) 拷到电脑，改
  python3 tools/set_stock_bootcmd.py --show /tmp/env.bin
  python3 tools/set_stock_bootcmd.py /tmp/env.bin --bootcmd \
      "nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot" \
      -o /tmp/env.new
  # 3) 传回设备，写回
  #    flash_erase /dev/mtd1 0x180000 4
  #    nandwrite -p -s 0x180000 -l 0x80000 /dev/mtd1 /tmp/env.new
  # 4) 立刻回读校验
  #    nanddump -s 0x180000 -l 0x80000 -f /tmp/env.chk /dev/mtd1
  #    cmp /tmp/env.new /tmp/env.chk
"""

import argparse
import os
import struct
import sys
import zlib

ENV_SIZE = 0x80000


def load(path):
    with open(path, "rb") as f:
        raw = f.read()
    if len(raw) > ENV_SIZE:
        sys.exit("输入长度 %#x 超过 env 区大小 %#x，检查是否 dump 了整块 boot 分区" % (len(raw), ENV_SIZE))
    if len(raw) < ENV_SIZE:
        raw = raw + b"\x00" * (ENV_SIZE - len(raw))
    stored = struct.unpack_from("<I", raw, 0)[0]
    calc = zlib.crc32(raw[4:]) & 0xFFFFFFFF
    return bytearray(raw), stored, calc


def parse_text(raw):
    text = bytes(raw[4:])
    end = text.find(b"\x00\x00")
    if end < 0:
        end = len(text)
    body = text[:end]
    items = []
    for part in body.split(b"\x00"):
        if not part:
            continue
        if b"=" not in part:
            continue
        k, v = part.split(b"=", 1)
        items.append([k, v])
    return items


def render(items):
    body = b"".join(k + b"=" + v + b"\x00" for k, v in items)
    out = bytearray(b"\x00" * ENV_SIZE)
    out[4:4 + len(body)] = body
    crc = zlib.crc32(out[4:]) & 0xFFFFFFFF
    struct.pack_into("<I", out, 0, crc)
    return out, crc, len(body)


def main():
    ap = argparse.ArgumentParser(description="离线修改原厂 SG350H 的 U-Boot env（bootcmd）")
    ap.add_argument("input", help="env 区 dump（512 KiB，或 boot 分区前 0x200000）")
    ap.add_argument("--offset", type=lambda s: int(s, 0), default=0,
                    help="若 dump 的是整个 boot 分区，指定 env 起点（0x180000）")
    ap.add_argument("--bootcmd", help="新的 bootcmd 值；省略则只打印")
    ap.add_argument("--bootdelay", help="顺带改 bootdelay（例如 5）")
    ap.add_argument("--show", action="store_true", help="打印当前变量后退出")
    ap.add_argument("-o", "--output", help="输出文件（默认 <input>.new）")
    args = ap.parse_args()

    data = open(args.input, "rb").read()
    if args.offset:
        data = data[args.offset:args.offset + ENV_SIZE]
    tmp = args.input + ".slice"
    with open(tmp, "wb") as f:
        f.write(data)
    try:
        raw, stored, calc = load(tmp)
    finally:
        os.unlink(tmp)

    print("CRC  存储 %#010x / 实算 %#010x  %s" % (stored, calc, "OK" if stored == calc else "不匹配（env 可能已损坏）"))
    items = parse_text(raw)
    print("变量 %d 个：" % len(items))
    for k, v in items:
        print("  %-12s = %s" % (k.decode(errors="replace"), v.decode(errors="replace")))

    if args.show or not (args.bootcmd or args.bootdelay):
        return

    if args.bootcmd is not None:
        val = args.bootcmd.encode()
        if b"\x00" in val:
            sys.exit("bootcmd 不能含 NUL")
        hit = False
        for it in items:
            if it[0] == b"bootcmd":
                print("bootcmd:\n  旧 %s\n  新 %s" % (it[1].decode(errors="replace"), val.decode()))
                it[1] = val
                hit = True
        if not hit:
            items.append([b"bootcmd", val])
            print("bootcmd: 原先不存在，已追加")

    if args.bootdelay is not None:
        val = str(args.bootdelay).encode()
        for it in items:
            if it[0] == b"bootdelay":
                it[1] = val
                break
        else:
            items.append([b"bootdelay", val])

    out, crc, blen = render(items)
    dst = args.output or (args.input + ".new")
    with open(dst, "wb") as f:
        f.write(out)
    print("\n已写出 %s（%d 字节正文，CRC32 %#010x）" % (dst, blen, crc))
    print("回写后用重新 dump 的 512 KiB 再做一次 --show 校验 CRC 与 bootcmd。")


if __name__ == "__main__":
    main()
