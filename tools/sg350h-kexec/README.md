# SG350H 免 TTL 安装

> **2026-12-04 定案：Linux 侧三条路全断，只能重刷带 DTB 补丁的固件。**
>
> 1. **mtdchar**：`/dev/mtd0`、`/dev/mtd3` 的 `flags=0x0`（没有 `MTD_WRITEABLE`），
>    `open(O_RDWR)` / `mtd write` / `fw_setenv` 全部 `-EPERM`。
> 2. **mtdblock**：`/dev/mtdblockN` 的 gendisk 被 `set_disk_ro()`，`mtdblkwrite write`
>    实测 `pwrite at 0x100000 failed: Operation not permitted` —— 这里原先写的
>    「`erase_write()` 不查 `MTD_WRITEABLE`」不成立，写根本到不了那一层。
> 3. **kexec**：设备上直接调 syscall（`kprobe.c`，24 KB 静态 aarch64）：
>
>    ```
>    kexec_load       -> ENOSYS                              # CONFIG_KEXEC 没编
>    kexec_file_load  -> -1 errno=9 (Bad file descriptor)     # 编了，但帮不上
>    ```
>
>    `kexec_file_load` 虽在，但 `drivers/of/kexec.c` 的 `image_load()` 用
>    `of_kexec_alloc_and_setup_fdt()` 从 `initial_boot_params` 克隆 live 设备树，
>    DTB 没有注入点，`read-only` 会原样带进新内核；而 `--dtb` 只有 legacy 支持。
>
> **别再拿 kallsyms 判 kexec**：`__arm64_sys_kexec_load` 存在、地址也和
> `sys_ni_syscall` 不同，两件事都证明不了什么 —— arm64 的 `COND_SYSCALL`
> （`arch/arm64/include/asm/syscall_wrapper.h`）把空桩编成一个独立函数
> `__arm64_sys_##name() { return sys_ni_syscall(); }`，符号名与地址形态和真实现
> 完全一样。只能真调一次看 errno。
>
> 现行方案：`sy1989/ZWRT` 分支 `feat/sg350h-unlocked-build`，DTS 里 `read-only` 8→4，
> `sysupgrade -n` 换掉内核 + 重建 UBI 即可，不需要串口。
>
> **2026-12-05 追加定案：`kexec_file_load` 加载能成功，`-e` 一定失败，根因在固件。**
>
> 设备上实测 `kexec -l ... Image-diag` 全部 `rc=0`、`/sys/kernel/kexec_loaded` 从 0 变 1，
> 但 `kexec -f -e` 之后新内核从未跑起来（initramfs 里的 `/init` 一个字节都没写出去，
> mtd3+0x200000 始终全 FF）。5 次尝试（裸 Image / 带 initrd / 带 cmdline / 不带 cmdline /
> 带 mem-min）现象完全一致 —— 说明失败点不在我们传的参数上。
>
> 真正的失败点在 `kernel_kexec()` 的 `machine_shutdown()`：arm64 必须先 park 所有从核，
> `smp_shutdown_nonboot_cpus()` → `cpu_down()` → `cpu_die()` →
> `arch/arm64/kernel/psci.c: psci_cpu_die()` → `psci_ops.cpu_off()`（PSCI `CPU_OFF`）。
> 这块板子的 BL31 没把 `CPU_OFF` 做对，SMC 不返回（或返回失败后
> `panic("psci: cpu %d failed to shutdown")`），于是永远跳不到新内核。
>
> **用 CPU 热插拔验证**（走的是同一条 `cpu_die` 路径，零风险、不写 flash）：
>
> ```sh
> echo 0 > /sys/devices/system/cpu/cpu1/online
> ```
>
> 实测结果：命令挂住、ssh 立刻断、整机失联，约 30 秒后由看门狗复位（`uptime` 归零，
> `dmesg` 无任何 `CPU1 is now offline`）。固件 `psci: PSCIv1.0 detected`、`method = smc`、
> `compatible = "arm,psci-0.2"`，u-boot 里没有任何 PSCI 实现（只有 7 处属性名字符串），
> 所以改不了 —— 这是 BL31 的问题，不是内核配置问题。
>
> **`--mem-min/--mem-max` 不用再试**：`kexec_file_load` 的 syscall 签名
> `(kernel_fd, initrd_fd, cmdline_len, cmdline_ptr, flags)` 里根本没有内存范围参数，
> 那是 legacy `kexec_load` 专用。file 模式对 `--dtb` 也是静默忽略（传不存在的文件都 `rc=0`）。
>
> **唯一理论出路：`maxcpus=1`。** 只有 CPU0 在线时 `smp_shutdown_nonboot_cpus()` 无事可做，
> 不会碰 `CPU_OFF`，kexec 就能过去。但 `maxcpus=1` 必须出现在 **boot cmdline** 里，而
> cmdline 来自 kernel1 里 FIT 的 DTB（`zxboot` 用 `get_dts_neglect_bootargs_up_mode_info`，
> u-boot 的 `bootargs` env 变量并不生效）。改它要写 kernel1（mtd2 本身可写），
> 改坏就没有 TTL 可救 —— 风险和收益都不如直接刷解锁固件。
>
> **结论：这台机器上 kexec 不通，别再试。** 走 `sysupgrade -n` 刷解锁固件。
> 下面「方案 B：诊断内核 Image-diag」只在**固件 PSCI 正常**的板子（如 F7005MV3）上成立。
>
> 下面 kexec / fdtpatch / mtdblkwrite 的内容保留作背景，**不要再执行**。

## mtdblkwrite（2026-12-04 实测：`/dev/mtdblock` 同样 `-EPERM`，不通）

```
mtdblkwrite blank <mtdN> <offset> <len> [bs]             # 只读：检查是否全 0xFF
mtdblkwrite probe <mtdblockN> <mtdN> <offset> [bs]       # 零变化探针：原样擦写回
mtdblkwrite write <mtdblockN> <mtdN> <offset> <file> [bs]# 写入并回读逐字节校验
```

- 目标区非空白时拒绝写入（`-f` 强制），probe 同理；
- 每次写完 `fsync` + `close`（`mtdblock_release` 会刷 cache）+ `sync`，再从 `/dev/mtdN`
  （只读通道，走 `mtd_read`，绕过 mtdblock cache）回读逐字节比较；
- 静态 aarch64 musl，38 KB，`zig cc -target aarch64-linux-musl -static`（`build.sh`）。

---

# 历史方案：kexec 诊断内核

ZWRT / 原厂的 `/dev/mtd0`(boot) 与 `/dev/mtd3`(others) 都由 DTB 标了 `read-only`，内核里
`fw_setenv`、`mtd write`、`dd` 全部 -EPERM。这里换一个思路：**不改 flash 里的 DTB，只在
kexec 进内存的那个内核里把属性名改掉**，于是 initramfs 能写，写完重启就回到原系统。

思路与 F7005 的 `flash-script-25.zip` 一致（kexec + 诊断内核 + initramfs 写 env/bootweb），
差别是 SG350H 不需要另编诊断内核：直接 kexec **当前这个内核**，只把 live FDT 里
`read-only` 这个字符串改掉（等长替换，DTB 结构不动）。

## 为什么不是「另编一个忽略 read-only 的内核」

`ofpart_core.c` 判的是属性名：

```c
if (of_property_read_bool(pp, "read-only"))
        parts[i].mask_flags |= MTD_WRITEABLE;
```

所以只要 live FDT 里那个字符串表项不叫 `read-only`，就等价于打了 F7005 那个补丁。
字符串表只有一处 `read-only\0` 被所有分区节点共用，改成 `read-onlX\0`（同样 10 字节）
就一次全放开，`tot_len`、各偏移、结构块一个字节都不用动。flash 里的 DTB 原封不动，
下次正常开机还是原来的只读表。

## 前提（已在本机确认）

- `7.3.7 #0 SMP PREEMPT aarch64`，MemTotal 416 MB；
- `/sys/kernel/kexec_loaded` 存在，kallsyms 里 `kexec_file_load` 与
  `__arm64_sys_kexec_load` 两个符号都在 → 两条 syscall 都能用；
- 分区名按 `/proc/mtd` 取：`boot`(2 MiB) 与 `others`(6 MiB@0x4200000)。

## 写入位置

| 目标 | 分区 | 偏移 | 长度 | 内容 |
| --- | --- | --- | --- | --- |
| bootweb | `others`(mtd3) | +0x100000（绝对 0x4300000） | 0x80000 | `out/bootweb-sg350h.img` |
| env | `boot`(mtd0) | +0x180000 | 0x80000 | `mkenv.py` 生成的块（单副本，CRC 覆盖 0x7FFFC） |

bootcmd 改成 `nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot`：
窗口内没人访问 `/recover` 就返回，`zxboot` 照常起原系统。

## 顺序

`init` 先写 bootweb、再写 env。理由是失败时还能救：env 没写成功 → bootcmd 还是 `zxboot`，
系统照常启动，只是进不了页面；反过来先写 env 再写 bootweb，一旦 bootweb 没落盘，开机
`bootm` 失败才落到 `zxboot`，白折腾一轮。

## 第 0 步：备份（必做）

```sh
IP=192.168.1.1
ssh root@$IP "dd if=/dev/mtd0 bs=1024 count=2048 2>/dev/null" > boot.orig.bin
ssh root@$IP "dd if=/dev/mtd3 bs=1024 count=1024 2>/dev/null" > others-head.orig.bin
sha256sum boot.orig.bin others-head.orig.bin
```

`boot.orig.bin` 应当是 2 MiB，sha256 与 `2ddcc300…`（BTL）/整档 `b478991c…` 那台一致就能对上号。

## 第 1 步：生成新 env（PC 侧，不碰设备）

```sh
python mkenv.py patch boot.orig.bin -o env-new.bin     # 直接吃 2 MiB 的整分区 dump
python mkenv.py show env-new.bin                       # 应看到 bootcmd= 新链，其余 14 条不变
```

`mkenv.py` 自己会校验原块 CRC、比对只有 `bootcmd` 变了、重建后重新解析一遍。
实测本机：15 条变量、数据区 837 字节、新 CRC `0xee90b867`，差异只在 `0x0..0x346`。

## 第 2 步：设备侧取 kernel Image

`kernel1`(mtd2) 是 legacy uImage（64 字节头 + 载荷），kexec 要的是去掉头的 Image：

```sh
ssh root@$IP 'mkdir -p /tmp/kx && cd /tmp/kx && \
  dd if=/dev/mtd2 bs=65536 count=320 2>/dev/null > k.uimg && \
  { dd if=k.uimg bs=64 skip=1 2>/dev/null | gunzip -c > Image 2>/dev/null ||
    dd if=k.uimg bs=64 skip=1 2>/dev/null | xz -dc --format=lzma > Image 2>/dev/null ||
    dd if=k.uimg bs=64 skip=1 2>/dev/null > Image; } ; \
  dd if=Image bs=1 skip=56 count=4 2>/dev/null | base64 ; ls -l Image'
```

最后那行 base64 必须是 `QVJNZA==`（arm64 Image 的 `ARM\x64` magic）。不是就说明压缩方式
没猜对，把 `dd if=/dev/mtd2 bs=64 count=1 | base64` 的结果发我看 uImage 头（第 30 字节是
压缩方式：1=gzip 2=bzip2 3=lzma 4=lzo）。

## 第 3 步：probe 轮（不写任何 flash）

```sh
scp -O init mtdrw fdtpatch kexec libz.so.1 liblzma.so.5 root@$IP:/tmp/kx/
scp -O out/initramfs-probe.cpio root@$IP:/tmp/kx/

ssh root@$IP 'cd /tmp/kx && cat /sys/firmware/fdt > fdt.bin && ./fdtpatch fdt.bin fdt-rw.dtb && \
  LD_LIBRARY_PATH=/tmp/kx ./kexec -s -l Image --initrd=initramfs-probe.cpio \
    --dtb=fdt-rw.dtb --command-line="console=ttyAMA0,115200 rdinit=/init" ; \
  echo rc=$? ; cat /sys/kernel/kexec_loaded'

ssh root@$IP 'cd /tmp/kx && LD_LIBRARY_PATH=/tmp/kx ./kexec -f -e'
```

`-s` 是 `--kexec-file-syscall`：这台机器 `kexec_load` 与 `kexec_file_load` 都在，显式走 file
路径，`--dtb` 才会被采用。`-l` 报 EPERM/ENOSYS 就改成 `-l --mem-min=0x88000000
--mem-max=0x9b000000` 走传统路径。`-e` 只带 `-f`（不加 `-f` 会走 `/sbin/shutdown`，那只是普通
重启，看着像跳转失败）。

判据（串口或 ssh 断了也没关系，它会自己重启回原系统）：

```
boot -> /dev/mtd0 size=0x200000 erasesize=0x20000
others -> /dev/mtd3 size=0x600000 erasesize=0x20000
mtd0 flags=0x0                    ← 关键：不再是 0x400
mtd3 flags=0x0
/dev/mtd0 O_RDWR=ok /dev/mtd3 O_RDWR=ok
PROBE OK: writable mtd, no write requested
```

`flags` 还是 `0x400` 或者 `O_RDWR=DENIED` → DTB 替换没生效（`fdtpatch` 会打印改了几处，
真实 DTB 一般是 1 处），别往下走。

## 第 4 步：写轮

```sh
python mkcpio.py write -o out/initramfs-write.cpio \
  --init init --mtdrw mtdrw --env env-new.bin --bootweb ../../out/bootweb-sg350h.img
scp -O out/initramfs-write.cpio root@$IP:/tmp/kx/
```

重复第 3 步的两条 ssh，只把 `initramfs-probe.cpio` 换成 `initramfs-write.cpio`。
串口会依次打印：

```
write+verify ok /dev/mtd3 @0x100000 len=0x80000
write+verify ok /dev/mtd0 @0x180000 len=0x80000
ALL OK, rebooting
```

重启后 `http://192.168.1.2/recover` 五秒内可达；进不去就断电重来（flash 只在上面两段被改）。

## 回滚

- bootweb：`others` +0x100000 那 512 KiB 用 `others-head.orig.bin` 的对应片覆盖，
  或直接 `nand erase 0x4300000 0x80000`（U-Boot 里），无所谓——bootcmd 不指它就不影响启动。
- env：`env` 用 `mkenv.py` 从 `boot.orig.bin` 切出原块（`restore` 只校验，写回还是走这套
  kexec 流程），或者 TTL 打断后 `setenv bootcmd zxboot; saveenv`。

## 方案 B：诊断内核 Image-diag（唯一不改 flash 的写入办法）

`kexec_file_load` 不接受 `--dtb`（`--command-line` 同样被忽略），所以别在 DTB 上做文章，
改内核里的 `ofpart_core.c`：见到 `read-only` 属性也不再置 `MTD_WRITEABLE`。这是 F7005MV3
5 分区那套的原样移植，补丁本体只有 5 行。

### 出 Image-diag

`sy1989/ZWRT` 分支 `feat/sg350h-unlocked-build`，workflow 勾 `diag=true`：

- 编译完成、固件打包完之后跑 `tools/unlock/prepare-diag.sh`；
- 只 `make Image`，不重打固件；但整轮 run 仍要 ~80 min（预热占大头）；
- 产物在 artifact `image-diag-<slug>-zte-zx279133`，文件名 `Image-diag`；
- 该步骤 `continue-on-error`，失败不影响固件产物。

不需要内核树就能验补丁逻辑：

```
PATCH_ONLY=1 sh tools/unlock/prepare-diag.sh   # 打补丁（幂等，重复跑不会叠加）
REVERT=1     sh tools/unlock/prepare-diag.sh   # 还原，应与原始文件逐字节相同
```

### 上板：分两轮写

initramfs 里带哪个 payload 就写哪个，两个都没带就只探测——不再需要 `/do-write` 开关：

| cpio | 写什么 | 什么时候用 |
| --- | --- | --- |
| `out/initramfs-probe.cpio` | 不写，只打印 `/proc/mtd`、flags、`O_RDWR` 结果 | 确认新内核里分区真的可写 |
| `out/initramfs-web.cpio` | 只写 bootweb（others + 0x100000） | **第一轮**：bootcmd 不动，失败也照常起原系统 |
| `out/initramfs-env.cpio` | 只写 env（boot + 0x180000） | **第二轮**：页面已验证，再改 bootcmd |
| `out/initramfs-all.cpio` | 两个都写 | 赶时间 |

```sh
# PC
scp -O Image-diag root@10.10.10.21:/tmp/kk/Image
scp -O kexec fdtpatch init libz.so.1 liblzma.so.5 out/initramfs-web.cpio \
       root@10.10.10.21:/tmp/kk/

# 板端
cd /tmp/kk && chmod +x kexec init fdtpatch
export LD_LIBRARY_PATH=/tmp/kk
./kexec -l --initrd=initramfs-web.cpio Image   # 只加载
cat /sys/kernel/kexec_loaded                    # 应为 1
./kexec -f -e                                   # -f 不能省（OpenWrt 有 /sbin/shutdown）
```

- **不要加 `-c`**（legacy 专用，`kexec_file_load` 会拒绝）；
- **不要加 `--dtb`**（会被忽略，这正是要诊断内核的原因）；
- 没有串口就看不到 initramfs 的输出，`init` 写完自己 `reboot`，结果靠重启后从 Linux 侧回读：

```
dd if=/dev/mtd3 bs=1024 skip=1024 count=512 2>/dev/null | md5sum
md5sum bootweb-sg350h.img        # 两个值相等 = 写入成功
dd if=/dev/mtd0 bs=1024 skip=1536 count=512 2>/dev/null > env-back.bin
python mkenv.py show env-back.bin | grep bootcmd
```

两轮之间等板子自己起来（约 30 s），第二轮换 `initramfs-env.cpio` 重来一次。

## 风险与边界

- **擦除单位是 128 KiB**：env 那 0x80000 是 4 个块，`mtdrw` 一次擦完。掉电窗口比只改一块大；
  已知本机 env 数据全在第 1 块（`0x0..0x346` 有差异，后 3 块是 0x00 填充），后续可以把
  `bw_env_set()` 和这里的 init 都收窄成"只擦第 1 块"，需要先回读确认后 3 块仍是 0x00。
- **坏块**：`mtdrw` 的 erase 撞到坏块会返回非 0，init 立即 stop 并重启；不会继续往下写。
- `fdtpatch` 只用于这一次 kexec，flash 里的 DTB 不变；但它在 live FDT 上把所有
  `read-only` 都改名了，别的驱动若也读这个属性会受影响——所以这个内核只跑 initramfs，
  写完立刻重启，不要拿它当日常系统。
- 这套东西**不进固件**，`tools/sg350h-kexec/` 只是安装工具。

## 文件来源

| 文件 | 来源 |
| --- | --- |
| `kexec`、`libz.so.1`、`liblzma.so.5` | `flash-script-25.zip` 的 `kexec-kit/`（kexec-tools 2.0.31，Alpine aarch64 musl） |
| `mtdrw` | 同上，仓库根 `mtdrw/mtdrw.c` 的静态构建（MEMERASE + write，不带 OOB） |
| `init`、`fdtpatch` | 本目录 `init.c` / `fdtpatch.c`，`zig cc -target aarch64-linux-musl -static -Os -s` |
| `mkenv.py`、`mkcpio.py` | 本目录，纯 Python，无第三方依赖 |
