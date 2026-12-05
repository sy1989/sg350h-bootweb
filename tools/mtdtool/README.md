# mtdtool — 裸 MTD 诊断工具

设备上 mtd-utils 的 `nandwrite` 在这个版本里有个硬伤：

```
nandwrite -o / -O  →  "Input file is not page-aligned"
```

它用 `writesize`(2048) 做输入对齐检查，而带 OOB 的页尺寸是
`writesize + oobsize`(2048+64=2112)，`2112 % 2048 = 64 ≠ 0`，所以**任何带 OOB 的写入
都会被拒**，加 `-p` 也只会 pad 成 4096 让 OOB 错位。

本工具直接发 `MEMREADOOB64` / `MEMWRITEOOB64` / `MEMERASE64` 三个 ioctl，
绕开用户态那段检查，用来确认「擦除到底有没有清 spare」「spare 到底能不能写」。

单文件、无依赖、静态 aarch64，设备上不需要任何库。

## 编译

PC 侧，Rust 即可，不需要交叉工具链（musl target 自带 crt 和 rust-lld）：

```sh
rustup target add aarch64-unknown-linux-musl
rustc -O --target aarch64-unknown-linux-musl \
      -C linker="$(rustc --print sysroot)/lib/rustlib/x86_64-pc-windows-gnu/bin/rust-lld.exe" \
      -C linker-flavor=ld.lld -C panic=abort -C strip=symbols \
      mtdtool.rs -o mtdtool
```

产物：ELF 64-bit LSB, AArch64, 静态（`e_type=2`，无 `PT_INTERP`），约 400 KB。

Linux / macOS 下把 `-C linker=...` 换成 `-C linker=rust-lld` 即可。

## 命令

```
mtdtool info     <dev>
mtdtool bad      <dev> <block-off>
mtdtool erase    <dev> <off> <len>
mtdtool roob     <dev> <page-off> [len]
mtdtool woob     <dev> <page-off> <file>       # file 必须正好 oobsize 字节
mtdtool rawread  <dev> <off> <len> [outfile]   # MTD_FILE_MODE_RAW
mtdtool rawwrite <dev> <off> <file>            # MTD_FILE_MODE_RAW
mtdtool normal   <dev>
```

偏移接受 `0x` 十六进制或十进制。`erase` 要求 offset/length 都是 eraseblock 整数倍，
`roob`/`woob` 要求 page 对齐。

## 诊断流程

```sh
./mtdtool info /dev/mtd3

# 0. 先备份整个 bootweb 槽位（512 KiB）
./mtdtool rawread /dev/mtd3 0x100000 0x80000 /tmp/slot.bin

# 1. 现状：OOB 里是不是旧 ECC
./mtdtool roob /dev/mtd3 0x100000

# 2. 擦一块，再看 OOB
./mtdtool erase /dev/mtd3 0x100000 0x20000
./mtdtool roob  /dev/mtd3 0x100000
```

第 2 步的结果就是判决：

| OOB 变成 | 结论 |
| --- | --- |
| 全 `ff` | 擦除正常，问题在「写入时 ECC 没进 spare」 |
| 仍是旧 ECC | 硬件擦除根本没还原 spare，颗粒/驱动层面就不对 |

## 已知结论（2026-12-05）

- `nandwrite` 写**主区完全正确**：`nanddump -n` 读出完整 uImage 头，
  `size=0x7ffc0`(524224)、`load=entry=0x93000000`、名字 `bootweb-sg350h` 全对。
- 唯一缺陷是每页 OOB 的 4×7 B ECC 没被重写。
- 读路径可信：好页（0x580000）读干净，坏页（0x100000）报 4 段不可纠错，分得很准。
- `dmesg` 有 `forcing PIO transfers for ZTE compatibility`，嫌疑集中在这层 PIO 兼容代码。
