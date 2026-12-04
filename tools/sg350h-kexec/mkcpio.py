#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""打包 initramfs（未压缩 newc cpio）。

7.3.x 内核不一定开了 CONFIG_RD_GZIP，所以这里刻意不压缩；不依赖系统 cpio。

    python mkcpio.py probe  -o initramfs-probe.cpio --init init --mtdrw mtdrw
    python mkcpio.py write  -o initramfs-write.cpio --init init --mtdrw mtdrw \
                            --env env-new.bin --bootweb ../../out/bootweb-sg350h.img
"""
import argparse
import os
import stat
import sys
import time


def entry(name, mode, data, ino, mtime):
    nb = name.encode() + b"\0"
    nlink = 2 if stat.S_ISDIR(mode) else 1
    hdr = "".join((
        "070701",
        f"{ino:08x}", f"{mode:08x}",
        "00000000", "00000000", f"{nlink:08x}", f"{int(mtime):08x}",
        f"{len(data):08x}",
        "00000000", "00000000", "00000000", "00000000",
        f"{len(nb):08x}", "00000000",
    )).encode()
    out = hdr + nb
    out += b"\0" * ((4 - len(out) % 4) % 4)
    out += data
    out += b"\0" * ((4 - len(out) % 4) % 4)
    return out


def build(path, files, flags):
    """files: [(名字, 本地路径, 是否可执行)]；flags: 要 touch 的标记文件名。"""
    ino = 0
    now = time.time()
    with open(path, "wb") as f:
        f.write(entry(".", 0o040755, b"", ino, now)); ino += 1
        f.write(entry("dev", 0o040755, b"", ino, now)); ino += 1
        f.write(entry("proc", 0o040755, b"", ino, now)); ino += 1
        f.write(entry("sys", 0o040755, b"", ino, now)); ino += 1
        f.write(entry("tmp", 0o041777, b"", ino, now)); ino += 1
        for name, local, ex in files:
            data = open(local, "rb").read()
            mode = 0o100755 if ex else 0o100644
            f.write(entry(name, mode, data, ino, now)); ino += 1
        for flag in flags:
            f.write(entry(flag, 0o100644, b"", ino, now)); ino += 1
        f.write(entry("TRAILER!!!", 0, b"", 0, 0))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=("probe", "write"))
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--init", default="init")
    ap.add_argument("--mtdrw", default="mtdrw")
    ap.add_argument("--env")
    ap.add_argument("--bootweb")
    a = ap.parse_args()

    files = [("init", a.init, True), ("mtdrw", a.mtdrw, True)]
    flags = []
    if a.mode == "probe":
        flags.append("probe")
    else:
        # 带哪个就写哪个：只给 --bootweb 是"先放页面、不动 bootcmd"那一轮，
        # 只给 --env 是"页面已验证、再改启动命令"那一轮，两个都给就一次做完。
        for name, path in (("bootweb.img", a.bootweb), ("env.bin", a.env)):
            if not path:
                continue
            if not os.path.exists(path):
                sys.exit(f"缺文件：{path}")
            if os.path.getsize(path) != 0x80000:
                sys.exit(f"{path}: 必须是 0x80000 字节，实际 {os.path.getsize(path)}")
            files.append((name, path, False))
        if len(files) == 2:
            sys.exit("write 模式至少要给 --bootweb 或 --env 之一；两个都不给就用 probe")
        flags.append("write")
    for name, path, _ in files:
        if not os.path.exists(path):
            sys.exit(f"缺文件：{path}")
    build(a.out, files, flags)
    print(f"{a.out}: {os.path.getsize(a.out)} 字节，"
          f"{[n for n, _, _ in files]} + {flags}")


if __name__ == "__main__":
    main()
