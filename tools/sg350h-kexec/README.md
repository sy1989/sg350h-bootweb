# SG350H 上的 kexec：不支持（已实测定案）

这个目录原来是一套「用 kexec 跳进诊断内核写 flash」的安装工具（kexec 二进制、
initramfs、fdtpatch、mtdrw、mkenv 等）。**2026-12-04 / 12-05 两轮实测证明这台机器走不通**，
工具已全部删除，只留下面这个探针和结论。安装只能走 U-Boot（TTL / tftp），见
`docs/INSTALL-SG350H.md`。

## 结论

| 路径 | 实测结果 |
| --- | --- |
| `kexec_load`（legacy） | `ENOSYS` —— 内核没编 `CONFIG_KEXEC` |
| `kexec_file_load` | 加载 `rc=0`、`/sys/kernel/kexec_loaded` 变 1，但 `-e` 之后新内核从不运行 |
| `--dtb` | file 模式静默忽略（传不存在的文件也 `rc=0`），DTB 无注入点 |
| `--mem-min/--mem-max` | legacy 专用，file 模式不接受 |

`-e` 失败的根因不在参数：`kernel_kexec()` → `machine_shutdown()` →
`smp_shutdown_nonboot_cpus()` → `cpu_die()` → `psci_cpu_die()` 走 PSCI `CPU_OFF`，
而这块板的 BL31 没实现好这一条，SMC 不返回，于是永远跳不到新内核。零风险的旁证是
CPU 热插拔：`echo 0 > /sys/devices/system/cpu/cpu1/online` 会让整机失联、约 30 秒后看门狗复位。
U-Boot 里没有任何 PSCI 实现，固件侧改不了，所以这不是内核配置能解决的。

Linux 侧另外两条路也堵着：`/dev/mtdN` 没有 `MTD_WRITEABLE`（`open(O_RDWR)` 直接 `-EPERM`），
`/dev/mtdblockN` 被 `set_disk_ro()` 挡住（`pwrite: Operation not permitted`）。

**别再拿 kallsyms 判 kexec**：arm64 的 `COND_SYSCALL` 把空桩编成独立函数
`__arm64_sys_kexec_load() { return sys_ni_syscall(); }`，符号名和地址形态与真实现完全一样，
只能真调一次看 errno —— 这就是本目录 `kprobe.c` 存在的理由。

## 探针（唯一保留的测试）

`kprobe.c` 直接调两个 syscall，打印「空桩 / 实现在」；`kprobe` 是它的静态 aarch64 构建
（24 KB，musl，无需设备上有编译环境）。

```sh
scp -O kprobe root@192.168.1.1:/tmp/ && ssh root@192.168.1.1 /tmp/kprobe
```

预期输出（当前固件）：

```
kexec_load       -> ENOSYS  (空桩，内核没编这个 syscall)
kexec_file_load  -> -1 errno=9 (Bad file descriptor)  => 实现在，参数被拒
```

两个 syscall 都无副作用：`kexec_load(0,0,NULL,0)` 只做一次 `xchg(dest_image, NULL)`，
`kexec_file_load(-1,-1,0,NULL,0)` 在拿到 fd 前就返回。

重新构建（PC 侧，zig 自带 libc）：

```sh
zig cc -target aarch64-linux-musl -static -Os -s -Wall -o kprobe kprobe.c
```

## 历史

完整的工具链、initramfs 布局、`fdtpatch` 的等长替换思路、写轮/回滚步骤都已随工具删除；
需要时看 git 历史（删除 `tools/sg350h-kexec/` 工具那一版）与 `WORKLOG-2026-12-04.md`。
当前结论是：**kexec 在这台机器上不成立，不要再试。**
