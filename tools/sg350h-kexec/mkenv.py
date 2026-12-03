#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""SG350H U-Boot env 编辑（PC 侧，只处理文件，不碰设备）。

env 位置与格式（2026-12-03 在本机 boot dump 上实测）：

    0x180000..0x200000，512 KiB，单副本
    [0:4]  CRC32 小端，覆盖 [4:0x80000)（含尾部 0x00 填充，不是 0xFF）
    [4:]   key=value\\0 ... 双 \\0 结束
    15 条变量，实际占用 778 字节

用法：

    # 从设备拉一份（512 KiB）
    ssh root@192.168.1.1 "dd if=/dev/mtd0 bs=1024 skip=1536 count=512 2>/dev/null" > env.bin

    python mkenv.py show env.bin
    python mkenv.py patch env.bin -o env-new.bin            # 默认接 bootweb 启动链
    python mkenv.py patch env.bin -o env-new.bin --bootcmd '...'
    python mkenv.py restore env.bin                         # 只校验，不写

只改 bootcmd 一个变量，其余 14 条逐字节保留（包括 ethaddr 和 mtdparts）。
"""
import argparse
import struct
import sys
import zlib

ENV_OFF_DEFAULT = 0x180000
ENV_SIZE_DEFAULT = 0x80000

# 原厂 bootcmd 是 zxboot；串 ; zxboot 兜底：窗口内没人访问 /recover 时原系统照常启动。
DEFAULT_CHAIN = "nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot"


def load_block(path, offset=ENV_OFF_DEFAULT, size=ENV_SIZE_DEFAULT):
    """接受 512 KiB 的 env dump，也接受 2 MiB 的整个 boot 分区 dump。"""
    raw = open(path, "rb").read()
    if len(raw) == size:
        return raw
    if len(raw) >= offset + size:
        return raw[offset:offset + size]
    raise SystemExit(f"{path}: {len(raw)} 字节，既不是 0x{size:x} 的 env，"
                     f"也不够切出 0x{offset:x}+0x{size:x}")


def parse(blk):
    crc_stored = struct.unpack("<I", blk[:4])[0]
    body = blk[4:]
    crc_calc = zlib.crc32(body) & 0xFFFFFFFF
    if crc_stored != crc_calc:
        raise SystemExit(f"CRC 不匹配：header=0x{crc_stored:08x} calc=0x{crc_calc:08x}"
                         "（不是这台机器的 env，或块已损坏）")
    end = body.find(b"\x00\x00")
    tail = body if end < 0 else body[:end]
    pairs = []
    for item in tail.split(b"\x00"):
        if not item:
            continue
        if b"=" not in item:
            raise SystemExit(f"非法环境项：{item!r}")
        k, v = item.split(b"=", 1)
        pairs.append((k, v))
    return crc_stored, pairs


def build(pairs, size=ENV_SIZE_DEFAULT):
    body = b"".join(k + b"=" + v + b"\x00" for k, v in pairs) + b"\x00"
    room = size - 4
    if len(body) > room:
        raise SystemExit(f"变量区过长：{len(body)} > {room}")
    body += b"\x00" * (room - len(body))
    crc = zlib.crc32(body) & 0xFFFFFFFF
    return struct.pack("<I", crc) + body, len(body.rstrip(b"\x00"))


def show(path):
    blk = load_block(path)
    crc, pairs = parse(blk)
    print(f"块大小 0x{len(blk):x}  CRC=0x{crc:08x}  变量 {len(pairs)} 条")
    for k, v in pairs:
        print(f"  {k.decode():<16} {v.decode('latin1')}")


def patch(path, out, bootcmd, size=ENV_SIZE_DEFAULT):
    blk = load_block(path, size=size)
    _, pairs = parse(blk)
    old = next((v for k, v in pairs if k == b"bootcmd"), b"<none>")
    new = [(k, bootcmd.encode() if k == b"bootcmd" else v) for k, v in pairs]
    if b"bootcmd" not in [k for k, _ in new]:
        new.append((b"bootcmd", bootcmd.encode()))
    blob, used = build(new, size)
    # 自检：重建后的块必须能被同一套解析读回，且只有 bootcmd 变了
    _, again = parse(blob)
    if len(again) != len(new) or [k for k, _ in again] != [k for k, _ in new]:
        raise SystemExit("自检失败：变量表重建后形状变了")
    changed = [k for k, v in again if dict(pairs).get(k) != v]
    if changed != [b"bootcmd"]:
        raise SystemExit(f"自检失败：相对原块变化的变量是 {changed}，只允许 bootcmd")
    open(out, "wb").write(blob)
    print(f"原 bootcmd: {old.decode('latin1')}")
    print(f"新 bootcmd: {bootcmd}")
    print(f"变量 {len(new)} 条，数据区 {used} 字节，新 CRC=0x{struct.unpack('<I', blob[:4])[0]:08x}")
    print(f"已写入 {out}（0x{len(blob):x} 字节）")


def main():
    ap = argparse.ArgumentParser(description="SG350H U-Boot env 编辑（0x180000 / 0x80000）")
    sub = ap.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("show", help="校验 CRC 并列出变量")
    s.add_argument("dump")

    p = sub.add_parser("patch", help="只改 bootcmd，输出新 512 KiB 块")
    p.add_argument("dump")
    p.add_argument("-o", "--out", required=True)
    p.add_argument("--bootcmd", default=DEFAULT_CHAIN)

    r = sub.add_parser("restore", help="只校验现有块（写回由 kexec init 做）")
    r.add_argument("dump")

    a = ap.parse_args()
    if a.cmd == "show":
        show(a.dump)
    elif a.cmd == "restore":
        show(a.dump)
        print("校验通过，可作为 /env.bin 的还原源")
    else:
        patch(a.dump, a.out, a.bootcmd)


if __name__ == "__main__":
    sys.exit(main())
