# SG350H bootweb

这是 SG350H（含 ZWRT 与原厂固件）的独立轻量恢复程序，从 RAM 运行（uImage 加载/入口 `0x93000000`），**不是可刷的 U-Boot**。首次安装见下方「安装指南」，之后可用页面自升级。

固件只有一种：默认就编出的设备构建，擦写回调始终在里面（没有只读版，只读镜像救不了砖）。写入按保护区、写窗口和运行时指纹门禁 fail-closed。真机 bring-up 尚未完成，见文末「已知限制」。

## 安装指南

两种装法，按机器当前状态选：

| 方式 | 适用 | 需要 |
| --- | --- | --- |
| boot 模式（U-Boot 控制台 + TFTP） | 任何状态：原厂固件、ZWRT、系统已经起不来 | 3.3V USB-TTL、网线、电脑上的 TFTP 服务 |
| 原厂分区可写时 telnet 安装 | `boot`、`others` 确实可写（解锁 DTB 的固件），系统能正常启动 | root shell，不用拆机接串口 |

两条路写的是同一样东西：把 `out/bootweb-sg350h.img`（当前 512 KiB）放到 `others` 尾部的 `0x4300000`，再把 `bootcmd` 指过去。镜像只有这一种，没有现成的就先按下面「在本机构建」生成。

### 方式一：boot 模式安装（U-Boot 控制台 + TFTP）

准备：

- 镜像 `out/bootweb-sg350h.img`；长度看 `tools/mk_sg350h_img.py` 的输出或 `ls -l`，最小 `0x80000`。
- 3.3V USB-TTL，只接 `GND`/`TX`/`RX`（TX↔RX 交叉），**不接 VCC**；串口 `115200 8N1`，流控 None。
- 电脑有线网卡设 `192.168.1.100/24`（网关可空），TFTP 服务放行 UDP 69，镜像放 TFTP 根目录，网线接光猫 2.5G 口。
- U-Boot 默认 `ipaddr=192.168.1.1`、`serverip=192.168.1.100`；不一致就按 `printenv` 的结果 `setenv`。

步骤：

1. 打开串口，上电瞬间连按回车（`bootdelay=1`），出现 `=>` 或 `ZXIC>` 就是进了 boot 模式。
2. 下载到 RAM，记下 `Bytes transferred` 的长度：
   ```
   tftpboot 0x93000000 bootweb-sg350h.img
   ```
3. 擦除 bootweb 窗口（4 MiB；不要碰 `0x4200000..0x4300000` 的 tag 和 `0x4780000` 的 VID 块）：
   ```
   nand erase 0x4300000 0x400000
   ```
4. 写入，长度用上一步打印的实际字节数（镜像最小时就是 `0x80000`）：
   ```
   nand write 0x93000000 0x4300000 0x80000
   ```
5. 先试运行，不改 bootcmd：
   ```
   nand read 0x93000000 0x4300000 0x80000
   bootm 0x93000000 serve
   ```
   串口打印 `attach-readonly-net-ready`、MAC 和 token 后，浏览器打开 `http://192.168.1.2/`。
6. 页面能打开、「自检」正常，再写 bootcmd（页面「bootweb 与 env」或串口二选一）：
   ```
   setenv bootcmd 'nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot'
   saveenv
   ```
   `; zxboot` 是兜底：10 秒窗口内没人访问 `/recover`、也没按住 Reset 3 秒，就继续启动原系统。镜像超过 512 KiB 时，把 `nand read` 的长度一起改成实际值（128 KiB 对齐）。
7. 断电重启验证：开机后 10 秒内访问 `http://192.168.1.2/recover`，或按住 Reset 键满 3 秒后打开 `http://192.168.1.2/` 进页面；错过窗口就照常启动系统，下次再试。

回退：`setenv bootcmd 'zxboot'; saveenv`，就回到原厂启动链；`0x4300000` 的镜像留着不影响启动。

### 方式二：原厂分区可写时 telnet 安装（SSH 同理）

前提是分区**真的可写**，先验证，任一条不满足就回方式一：

- 有 root shell：原厂固件 telnet（23 端口），或 ZWRT/ImmortalWrt 的 SSH。
- 工具齐全：`flash_erase`、`nandwrite`、`nanddump`（`nand-utils`）、`fw_printenv`/`fw_setenv`（`uboot-envtools`）。
- `boot`、`others` 的 flags 带 `0x400`（`MTD_WRITEABLE`）：
  ```
  cat /proc/mtd
  cat /sys/class/mtd/mtd3/flags      # 换成你的 others 编号
  ```
  出厂/未解锁固件这几块带 `read-only`，`open(O_RDWR)` 直接 `EPERM`，root 和 `chmod` 都解不开——只能先刷解锁 DTB 的固件，再回来走这条。

步骤（编号以 `/proc/mtd` 为准；下面按 ZWRT/ImmortalWrt 的 `boot=mtd0`、`others=mtd3` 写。原厂固件是 `boot=mtd1`、`others=mtd7`，`mtd0` 是整片，**命令里的设备名别照抄**）：

```
# 1. 传到 /tmp 并核对大小
ls -l /tmp/bootweb-sg350h.img

# 2. 备份 others（6 MiB）留底；-o 连 64 B OOB 一起备份，文件是每页 2112 B
#    （不带 -o 只有主区，6291456 B；带 -o 是 6488064 B，回写前要先剥掉 OOB）
nanddump -o -f /tmp/mtd3_others.bin /dev/mtd3

# 3. 擦除窗口起点（分区内偏移 0x100000）起 4 个 128 KiB 块
#    参数是「字节偏移 块数」，不是「块号 块数」
#    最后一行应打印 @ 160000；打印 @ 60000 就是偏移被对齐到 0 了，立刻停下重来
flash_erase /dev/mtd3 0x100000 4

# 4. 写入；设备名在前、镜像文件在后（顺序写反会报
#    "/tmp/bootweb-sg350h.img is not a character device"，而擦除已生效、槽位会被擦空）
#    -s 是分区内偏移；-N 遇坏块直接失败，而不是跳过让数据整体后移
nandwrite -p -N -s 0x100000 /dev/mtd3 /tmp/bootweb-sg350h.img

# 5. 回读校验，两个 sha256 必须一致；不要加 -o，否则 OOB 也进哈希，永远对不上
nanddump -s 0x100000 -l 0x80000 /dev/mtd3 | sha256sum
sha256sum /tmp/bootweb-sg350h.img

# 6. 写 env：设备名换成你的 boot 分区（ZWRT mtd0 / 原厂 mtd1）
cat > /etc/fw_env.config <<'EOF'
/dev/mtd0 0x180000 0x80000 0x20000
EOF
fw_printenv bootcmd
fw_setenv bootcmd 'nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot'

# 7. 落盘重启
sync; reboot
```

注意：

- `flash_erase` 的第三个参数是**字节偏移**，不是块号，第四个才是块数：`flash_erase /dev/mtd3 0x100000 4` 擦的才是 `others` 内偏移 `0x100000`（物理 `0x4300000`）。写成 `8 4` 会被当成 8 字节、向块边界取整到 0，实际擦掉的是分区开头 4 块，槽位一个字节都没动（2026-12-05 实机踩过）。镜像变大时块数跟着加，别只擦 512 KiB 就写更大的镜像；擦完核对打印，最后一行应是 `@ 160000`。
- 别用 `mtd -p 0x100000 write`：它的坏块检查按分区内相对偏移算，`-p` 时会查错块。用 `nand-utils` 的 `flash_erase` + `nandwrite -s`。
- 回读 sha256 对不上先别重启：带 `-N` 时坏块会让第 4 步直接报错；不带 `-N` 时看有没有打印 `Skipping bad block`，有就说明窗口里有坏块、数据被前移了。两种都要换一块干净窗口重来，别去擦坏块标记。
- `fw_env.config` 的设备/offset 写错会毁 env；写坏也不会变砖，U-Boot 会退回内置默认 env（`bootcmd=zxboot`）继续启动原厂系统，只是 `ethaddr` 丢了、MAC 变随机。`fw_setenv` 若因现有 env CRC 不对而拒绝写，别强行绕，回方式一让 bootweb 页面去写（它只改 bootcmd、按实际字节重算 CRC）。
- 缺工具：`opkg install uboot-envtools nand-utils`（nandwrite/nanddump/flash_erase 在 `nand-utils` 里，不叫 `mtd-utils`）。
- telnet 会话会超时：把第 3~7 步写进 `/tmp/install.sh` 再 `sh /tmp/install.sh` 跑，或另开一个窗口 `while :; do echo .; sleep 10; done` 保活，别在擦除/写入中途掉线。

两条路装完做同一件事：进页面「自检」跑一遍，在「bootweb 与 env」页确认 bootcmd 与 CRC；分区、坏块、回退的细节见 `docs/INSTALL-SG350H.md`。

### 需要写 U-Boot 区？（三档编译）

`boot` 分区头部 `0x0..0x180000` 是 BTL + `u-boot.bin`，是这块板唯一的在片写入器。默认构建**只锁死这一档**，仓库也只产出这一档；另外两档要自己编译：

| 档 | 编译参数 | `BW_UBOOT_WRITE_MODE` | `/api/state` | 实际可写起点 |
| --- | --- | --- | --- | --- |
| 锁定（默认） | 不加 | 0 | `can_uboot_write=false`，勾选框灰 | `0x180000` |
| 开放 U-Boot 代码区 | `--allow-uboot-write code` | 1 | `true` + `uboot_write_mode=1` | `0x20000`（BTL 仍锁死） |
| 整段全开 | `--allow-uboot-write all`（裸写该参数等价于 `all`） | 2 | `true` + `uboot_write_mode=2` | `0x0` |

两档都是在默认设备构建上加解锁参数，产物名分别是 `bootweb-sg350h-ubootcode.bin` 与 `bootweb-sg350h-ubootwrite.bin`：

```bash
python tools/build.py --zig <zig> --sg350h --allow-uboot-write code
python tools/build.py --zig <zig> --sg350h --allow-uboot-write all
# 两个 .bin 都要自己包成 uImage 才是可刷的镜像：
python tools/mk_sg350h_img.py --bin .build/bootweb-sg350h-ubootcode.bin \
    --out out/bootweb-sg350h-ubootcode.img
```

动手前先看清代价：

- 指纹门禁只校验 `0x0..0x20000`（`BW_BASE_SG350H`）。`code` 档写的正是这个窗口**之外**的 U-Boot 主体，所以写完门禁照样通过、页面还能进；`all` 档一旦写坏或改写 BTL，下次启动门禁不认，把手上的镜像全刷一遍也没用——U-Boot 仍在、系统还能起，但页面回不来，只能 TTL + TFTP 重刷 `0x0..0x20000`。
- 解锁同时改页面的「整片写」起点：锁死档从 `0x200000` 起（整个 boot 分区跳过），`code` 档从 `0x20000` 起（BTL 那 128 KiB 不写），`all` 档从 `0x0` 起。不勾「同时写入 boot 分区」时一律 `0x200000`。
- 默认挡位的 `protected` 是 `0x0..0x180000`；`code` 档收到 `0x0..0x20000`；`all` 档为空。

## 当前状态

| 部分 | 状态 |
| --- | --- |
| 单文件 HTML 页面 | `tools/page.py` 在构建时把 `web/` 的四个文件折成一个文档，预算 128 KiB（当前约 88.4 KiB / 90,542 B），无框架、CDN、外部字体或资源 |
| 校验核心、任务状态机、分区表与包格式校验 | 可编译；离线测试通过 |
| 原生 HTTP 服务 | 同一份 C 代码在电脑上测过上传、确认、断连与写入期间的状态查询 |
| TCP 网络栈 | 实际 lwIP 代码通过内存以太网测试；设备网口 DMA 未实测 |
| 厂商适配（SG350H） | 运行时发现 mtd/eth/RX hook + BTL 指纹门禁；只做映像范围校验，写 ABI 偏移待板级确认 |
| 裸分区恢复 / 整片恢复 / 重建 UBI / 自升级 | 已实现；用设备真实备份在本机执行器上验证，未做首次真机写入 |
| env / bootcmd 编辑 | 512 KiB 单副本；按原厂 `nand_read_skip_bad` 语义跳过坏块、紧凑成逻辑镜像，CRC 覆盖紧凑后的整块；只擦写逻辑首块对应的物理好块（首块坏时写第二块），其余好块原样保留；编辑后按同一顺序整块回读校验 |
| 整包 sysupgrade 写入器 | ZWRT 布局已实现：**无 UBI 的单槽包**（`rootsz=0`，rootfs 内嵌 kernel slot，如 initramfs/过渡固件）只写 kernel1，UBI 一个字节不动；**有 UBI 的 tar 包**（1.4 起 `root` 独立成 squashfs）必须建 ubi0——卷表与本工具布局完全一致（static `rootfs` + dynamic `rootfs_data`、两份 layout、`image_seq` 一致、留出坏块预留）才就地重写 rootfs 并释放用过的 overlay 块，否则自动整片重建，不会再复用 `ubimkvol` 建的 dynamic 卷表造成内核 `check_av` 拒绝 attach；页面「强制擦除重建」默认勾选；写完全部按内核视角回读自检（两份 layout + 卷表/VID 类型一致 + 真实 rootfs LEB），最后才写 kernel1；另有不换固件的「清空配置」；原厂 14 分区整片还原仍未实现 |
| 写保护 | 唯一锁定区是 BTL + U-Boot 代码 `0x0..0x180000`（BTL `0x0..0x20000`、U-Boot `0x20000..0x180000`）；其余分区（含 bootweb 自身、env、tags、vid）在写版固件中可写 |

除页面显式确认的操作外，本程序不修改设备分区、不刷机、不重启。构建产物不能当作 `uboot.bin`、串口救援镜像或 Linux 内核使用。

## 在本机构建（当前工作区）

依赖：Python 3.13、Zig 0.14.1、lwIP 2.2.0。构建脚本不下载安装软件，不连接设备；Capstone 和 IDA 只用于可选的静态逆向，不是编译依赖。

Zig 默认路径 `.build/toolchain/zig-x86_64-windows-0.14.1/zig.exe`，lwIP 默认来自 `.build/deps/lwip-2.2.0/src`；可用 `--zig`、`--lwip-dir` 指定。依赖指纹见 `tools/dependencies.lock.json`。只选取 BSD 网络栈源码，没有链接板级驱动。

一次性验证（重新编译宿主测试库与 AArch64 ELF、跑全部离线测试、写 `.build/offline-verification.json`）：

```bash
python tools/verify.py
```

宿主测试库启用 UBSan trap；原生程序保留 `x18`；所有 C 代码警告即错误。跳过测试视为失败，退出码 0 只表示离线检查通过，报告中所有硬件验收标志仍为 `false`。

分开构建与测试：

```bash
python tools/build.py --test-core --test-net --test-service --ubsan
python -m unittest discover -s tests -v
```

构建设备固件并打包成安装镜像：

```bash
python tools/build.py --sg350h
python tools/mk_sg350h_img.py                 # -> out/bootweb-sg350h.img
```

只有这一种构建和一个镜像：擦写回调和只读读路径在同一份二进制里，能不能写由保护区、写窗口和运行时门禁决定，不由编译开关决定。产物是 `.build/bootweb-sg350h.bin`，没有对应的只读版。

镜像是 legacy uImage，load/entry `0x93000000`，最小填充到 `0x80000`（512 KiB，4 个擦除块），代码+页面超出时按 128 KiB 向上增长，bootcmd 的读长度按镜像实际大小自动写；`--sg350h-base <SHA256>` 可覆盖 `0x0..0x20000` BTL 指纹（默认取本机实测值，不匹配则拒绝启动）。页面「设备信息」的版本来自 `BW_VERSION`（当前 `2026.12.03`）。安装命令见上方「安装指南」，回退与自检清单见 `docs/INSTALL-SG350H.md`。

**没有第二条安装路径**：kexec 在这台机器上实测不通（`kexec_load` 是 `ENOSYS` 空桩；`kexec_file_load` 加载得进去，但 `-e` 卡在 BL31 的 PSCI `CPU_OFF`，新内核起不来），原先的 kexec 安装工具已删除。`tools/sg350h-kexec/` 现在只剩一个无副作用的 syscall 探针 `kprobe.c` 和结论说明，供换固件后复核。

## 本机页面预览

```bash
python tools/serve_demo.py --port 8088 --layout sg350h-stock
```

打开 `http://127.0.0.1:8088`。`--layout` 可选 `sg350h-stock`（原厂 14 分区）或 `sg350h`（ZWRT 7 分区）。此服务器只监听本机、没有设备后端，按 Ctrl+C 退出；`--simulate-writes --base-boot <完整已知基底备份>` 也只改电脑里的稀疏 NAND 模型，不写备份文件或设备。

## 网络与入口

设备端 `192.168.1.2:80`（编译期可用 `--ip`、`--port` 修改，故意避开厂商 U-Boot 的 ipaddr），电脑设静态 `192.168.1.3/24`。**只有一个**时间参数：`--window-ms` 默认 `10000`（开机后的启动窗口，`0` 关闭自动窗口）。按住 Reset 满 3 秒是固定判定（`BW_RESET_HOLD_MS`），不是第二个窗口，也不需要参数。

| 入口 | 行为 |
|---|---|
| `bootm 0x93000000`（bootcmd 写法） | 开机后开**一个 10 秒窗口**：网络先起来，窗口内任意时刻 `GET /recover` 或按住 Reset 满 3 秒都能激活服务；其它请求一律 403 且不延长窗口。激活后常驻到重启（刷机不会被计时器掐断）；窗口到点无人触发则返回，bootcmd 继续启动系统 |
| 窗口内按住 Reset 3 秒 | 与 `/recover` **并行**：按键在网络轮询钩子里采样，10 秒内任意时刻开始按都算（例如第 6 秒按下、第 9 秒松手前按满 3 秒）；中途松手放弃计时。激活后直接访问 `/` 就是页面，不需要 `/recover` |
| `bootm 0x93000000 serve` | 常驻服务，TTL 手动进入，不设窗口 |

窗口内 ICMP 由 lwIP 应答，`ping 192.168.1.2` 可先确认设备在线。`POST /api/boot`（页面「启动已安装系统」）不写 flash、不重启，直接把控制权交回 bootcmd。

进门来源会写进日志，方便调试：串口与 `GET /api/log` 都有 `[bootweb] entry: reset-key (Reset hold 3000 ms, window 10000 ms)`（或 `entry: /recover (HTTP)`、`entry: serve`），`/api/state` 的 `entry` 字段和页面「设备信息」的「进入方式」也显示同一个结论。

Reset 键：gpio0 line0 = pinctrl pin14，mux 在 `0x10e20000[30:29]`（GPIO = 01），DATA 在 `0x10d10014` bit0（低 = 按下）。厂商 U-Boot 从不使用这个键，开机时该字段是 `00`，所以窗口期间做一次「读原值 → 写 01 → 读回校验 → 每次网络轮询采样 → 窗口结束写回原值」，只碰这 2 位，**不写 DIR 和输出寄存器**；claim 读回校验失败只关闭按键触发，`/recover` 仍可用。日志会打印 `[bootweb] reset: mux=xxxxxxxx ... data=xxxxxxxx`，那一行就是这套映射的现场证据。

## 分区与 bootweb 占位

![SG350H 分区与 bootweb 占位](docs/bootweb-layout-sg350h.svg)

bootweb 住在 **others 分区尾部的 4 MiB 窗口 `0x4300000..0x4700000`**（others 起址 `0x4200000` 的 +1 MiB 处）。原厂在这段只写 others 开头的 120 字节 tag 和 `0x580000` 的 ZXICVID 块，中间 4 MiB 两套布局都不用，刷它不影响系统启动；反过来，恢复 others 时必须跳过这个窗口，否则运行中的恢复镜像会把自己擦掉。

### 两套分区表（同一份镜像，运行时按 `0x200000` 首页内容识别）

| 起始 | 大小 | 原厂 `sg350h-stock`（layout 3） | ZWRT `sg350h`（layout 2） | 写入策略 |
|---|---|---|---|---|
| `0x00000000` | 2 MiB | `boot`（含 `env` 512 KiB @`0x180000`） | 同左 | `0x0..0x180000` **锁定**；env 可写（改 bootcmd） |
| `0x00200000` | 32 MiB | `kernel0` | `ubiconcat0` | 可写：由 `nand read` 紧凑读，padbad/skipbad 均可 |
| `0x02200000` | 32 MiB | `kernel1` | `kernel1` | 同上 |
| `0x04200000` | 6 MiB | `others` | `others` | 可写（含 `0x4300000` 的 bootweb，覆盖后需重刷） |
| `0x04800000` | 4 MiB | `tags`（parameter tags） | 同左 | 可写，固定偏移读：仅 padbad |
| `0x04C00000` | 179 MiB | `usercfg` … `plugin`（8 个分区） | `ubiconcat1` | 可写，MTD 后备：padbad/skipbad 均可 |
| `0x0FF00000` | 1 MiB | `vid`（GN25L95_datas） | 同左 | 可写，固定偏移读：仅 padbad |

两套表**物理上互为覆盖**：原厂 `kernel0` 就是 ZWRT `ubiconcat0`，原厂 `usercfg..plugin` 就是 ZWRT `ubiconcat1`；`0x0..0x4C00000` 段完全同址，差别只在名字和语义（原厂按分区直读，ZWRT 把两段拼成 211 MiB 的 `ubi0`）。运行时读 `0x200000` 首页：`UBI#` → layout 2，ZTE 头 `99999999 44444444 55555555 aaaaaaaa` → layout 3。选错表只会被校验拒绝，不会写错位置。

原厂 179 MiB 段内的 8 个分区：

| 起始 | 大小 | 名称 |
|---|---|---|
| `0x04C00000` | 8 MiB | `usercfg` |
| `0x05400000` | 4 MiB | `middleware` |
| `0x05800000` | 4 MiB | `wlan` |
| `0x05C00000` | 2 MiB | `phoneapp0` |
| `0x05E00000` | 2 MiB | `phoneapp1` |
| `0x06000000` | 30 MiB | `osgi0` |
| `0x07E00000` | 30 MiB | `osgi1` |
| `0x09C00000` | 99 MiB | `plugin_data`（API 名 `plugin`） |

**MTD 编号取自原厂 DTB 分区顺序**（`src/fdt.c:366` 的 `sg350h_stock()`，DTB 里 `whole` 是 mtd0），不是内部表的行号——env 是 boot 尾部的 512 KiB 子区，没有自己的 mtd。原厂 256 MiB 表：

| mtd | 标签 | mtd | 标签 |
|---|---|---|---|
| 0 | `whole`（整片视图） | 8 | `wlan` |
| 1 | `boot`（含 env） | 9 | `phoneapp0` |
| 2 | `parameter tags` | 10 | `osgi0` |
| 3 | `kernel0` | 11 | `plugin_data` |
| 4 | `middleware` | 12 | `osgi1` |
| 5 | `usercfg` | 13 | `phoneapp1` |
| 6 | `kernel1` | 14 | `GN25L95_datas` |
| 7 | `others` | | |

ZWRT 表 7 个 mtd：`boot`(0)、`ubiconcat0`(1)、`kernel1`(2)、`others`(3)、`parameter tags`(4)、`ubiconcat1`(5)、`GN25L95_datas`(6)。页面卡片标注的是这套 DTB 编号；写入 API 仍用内部名（`tags`/`plugin`/`vid`），两者只差显示。这 7 个只是 DTB 里的编号：ZWRT 内核把 `boot`、`others`、`parameter tags`、`GN25L95_datas` 注册成只读分区（DTS 里的 `read-only;`），`spi-nand` 节点又带 `partitions-only;` 不暴露整片 master，所以从 Linux 侧（`mtd`/`nandwrite`/`fw_setenv`）都写不进去——写这些位置只能走 U-Boot 提示符或本页（RAM 里跑，不经内核）。

### bootweb 自身的两个槽

| 地址 | 用途 | 说明 |
|---|---|---|
| `0x04300000` | 运行槽 | `bootcmd` 里 `nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000` 读的就是这里；默认读 512 KiB，镜像更大时读长度随镜像按 128 KiB 上取整 |
| `0x04500000` | 第二副本（高级模式可选） | 高级模式可把镜像写到窗口内任意地址（未对齐自动上取整到下一个 128 KiB 块首）；bootcmd 默认仍指 `0x4300000`，写到别处本身不改启动项，但勾选「升级后自动补命令」时会按目标地址改写链 |

镜像最小填充到 `0x80000`（512 KiB，4 个 128 KiB 整块；代码+页面约 294 KiB，其余是 `0xFF` 填充），超出时按 128 KiB 向上增长，`bootcmd` 的读长度跟着镜像实际大小走；写入是**紧凑**的：镜像第 k 块落到从目标地址起的第 k 个好块，坏块跳过而不是拒写，与 `bootcmd` 的 `nand read`（`nand_read_skip_bad`）同一顺序；窗口内好块不够放下镜像时 fail-closed 拒写，并提示换一个更靠前的地址。

### 两种 NAND 载体

SPI-NAND（`spi-nand0`，2 KiB 页 / 128 KiB 块 / 256 MiB / OOB 128 B）与并行 NAND（`nand0`，同页块粒度，OOB 64 B 或 128 B）都按同一套运行时发现放行：页/块 = 2 KiB/128 KiB、OOB 64/128 B、容量 256 MiB，并把命中的 `mtd geo=… name=…` 打到串口；形状不符时打 `mtd-shape …` 供现场判断。字段偏移与驱动无关，同一组 `0x70`/`0x98`/`0xa0` 对两家都成立；OOB 大小不参与写路径（ECC 由驱动放）。未接受 4 KiB 页/256 KiB 块与 128 MiB SKU（分区表是 DTB 的 `/part@128`）。并行 NAND 的写路径待真机复验 ECC 放置。

## 写入与恢复（写版固件）

页面左栏五个页：**系统刷写**、**分区刷写**、**整片写**、**bootweb 与 env**、**自检**，是同一文档的显示切换，切回来时文件选择、日志都还在。ZWRT 表（bootweb 装完就是这个布局）下「系统刷写」排在「分区刷写」上面，并且就是打开时停在的页；原厂表保持「整片写 → 分区刷写 → 系统刷写」的顺序、默认停在「分区刷写」。「NAND 布局」下拉在五个页里都常驻最上面（它决定写入按哪张表校验），只有下面的分区列表属于「分区刷写」页（列表按 `mtd1（boot）` 的写法排，mtd 编号在左成列、名称在括号里，点一下跳到对应卡片；卡片上仍写 `boot（mtd1）`，因为读卡片先看分区名）；选中 ZWRT 表时「整片写」按钮不出现（那一页固定按原厂表切片）。左栏顶部切换三张表：跟随设备 / 原厂 14 分区 / ZWRT 7 分区。`GET /api/layouts` 一次取回两张表。

「系统刷写」页有四张卡：**刷临时内存系统**（无 UBI 单槽包：只写启动槽，ZWRT 写 `kernel1`，原厂写 `kernel0`，不动 UBI/overlay）、**刷正式系统**（有 UBI 的 squashfs-sysupgrade tar 或带根的单槽包：只有卷表与本工具布局一致才只重写 `rootfs` 并释放旧 overlay，否则自动整片重建 `ubi0`；「强制擦除重建」默认勾选；写完按内核视角回读自检，最后写启动槽）、**清空配置**（只释放映射过的 overlay 块，等价 factoryreset，不重建 UBI）、**重建 UBI**（把两个拼接半区格式化成空 UBI，连 `rootfs` 卷都没有，等价 `ubiformat`；和上面三张一样都不碰 U-Boot 区）。两个不换固件的操作排在最后，越往下越彻底。

「自检」页是**只读**的：`GET /api/diag` 在服务循环里跑一遍十项检查（mtd 入口与 OOB 几何、分区表连续性、BTL 指纹、env CRC、bootcmd 链、升级窗口 4 块好坏、计时器单调、同一块两次读取是否一致、栈与 `__bss_end` 的距离、上传缓冲是否越出 DRAM），不擦除、不写入、不改 env，所以 bootcmd 已经写坏、页面还没接上启动命令时照样能跑。设备只回 `level`（2 通过 / 1 提醒 / 0 失败）和一句说明，**页面只按 `level` 上色**，改文案不会把红的变绿；`ms` 是整轮耗时。**自检不会自动跑**：进入本页只显示按钮，点一次才发请求——这一页是唯一不点就碰硬件的入口，所以触发权留给操作者。另有一个**手动**项：`GET /api/key` 读 `0x10e20000` 的 pin14 mux 位、`0x10d10000` 的 DIR bit0、`0x10d10014` 的 DATA bit0，用来核对 Reset 键（松开读一次、按住读一次，两次结论不同即说明引脚与极性都对）。开机时该字段是 `00`，这条路由会像 gate 一样**临时**写 01、采样、立刻还原，返回里 `mux_orig` 是原值、`claimed` 表示确实切换过；写回不生效则报「读数无效」而不猜。它不加进自动自检，因为读的是 U-Boot 未必映射的寄存器，踩空会当场异常。

「分区刷写」只列真实分区：`env` 是 `boot` 尾部的 512 KiB 子区，不作为卡片出现，它的读取与整块写入都在「bootweb 与 env」页（bootcmd 单变量编辑也在那里）。

### 裸分区恢复

`/api/upload/restore/<分区名>[/<模式>[/<偏移>]]` 接受单分区备份镜像，也接受整片 dump 切出的一片。模式以文件大小为主判据，服务端的大小表是权威：

| 文件大小 vs 分区 | 判定 | 写入语义 |
|---|---|---|
| 等于分区大小 | padbad（坏块原位补齐） | 文件块 i → 分区偏移 + i×128K（绝对偏移） |
| 更小且 128 KiB 对齐 | skipbad（紧凑写） | 文件块 k → 第 k 个**好块** |
| 更小但末尾不是整块 | skipbad + 补 0xFF（需 `_pad`） | 最后一块只写文件覆盖的页，其余留擦除态 0xFF |
| 等于 页数×(2048+芯片 OOB) | oob（整片带 OOB 备份） | 逐页剥 spare，只写数据；spare 前两字节非 0xFF 的块跳过 |
| 其它更大 | 拒绝 | 不是整片 OOB 备份；紧凑过的 OOB 备份丢了坏块位置 |

非整块对齐不是拒绝、是可选项：擦除按整块、写入按页，最后一块剩下的页自然读回 0xFF；但这也可能是被截断的 dump，所以补不补由人决定——页面弹一次确认，请求在模式后加 `_pad` 后缀（`<分区>/<模式>_pad[/<偏移>]`），`/api/state.restore.pad` 报告补了多少字节。跨表写入用表名前缀 `/api/upload/restore/<stock|zwrt>/<分区>/<模式>[/<偏移>]`。

关键护栏：

- **模式跟备份走**：分区大小 → padbad，更小且块对齐 → skipbad，两者不能互换（把 padbad 当 skipbad 写会在流里多插一个 0xFF 空块，后面全错位）。kernel0/kernel1 两种都收——U-Boot 用 `nand read`（`nand_read_skip_bad`）按好块顺序读，紧凑写正好把镜像拼回去；
- **OOB 备份只当坏块名册**：spare 开头两字节非 0xFF 即按坏块跳过，OOB 本身不回写（原厂 ECC 是纠错前的值，写回反而危险）。名册可能被填成 0xFF（padbad 导出时连 spare 一起填），此时全凭设备开机扫出的坏块表，两者取并集；名册标坏超过 1/8 的块视为布局不匹配直接拒绝；
- **OOB 大小是芯片属性**：`/api/state.oob_bytes` 上报实时 `mtd_info.oobsize`，校验层按它校验 stride，64 B 的 dump 拿到 128 B 芯片上会被拒绝；
- **坏块只损失它自己那 128 KiB**：padbad 遇到镜像全 0xFF 的坏块就原位跳过，有真实数据则在第一个擦除动作前失败；skipbad 让开坏块，写到分区末尾即停，把未写入字节数记进 `restore.truncated`（`truncated_ff` 标明这段原本是否全 0xFF），页面按「坏块×128K + 镜像 > 分区」提示后可由人确认强行写；`restore.skipped` 记录未写入的坏块数；
- **固定偏移读的分区只收 padbad**（boot 里的 BTL/U-Boot 代码、others 的 tag 与 ZXICVID、tags、vid）：紧凑写会让坏块之后的内容前移，按固定偏移找数据的一方就找不到了；
- 写前擦除本片涵盖的全部好块，写后逐块回读 SHA256，保护区哈希审计照常；
- 单分区文件超过 24 MiB 上传缓冲时页面自动切片走同一套偏移接口；**skipbad 紧凑备份不能切片**（依赖整份镜像的坏块分布），超过上限只能改用 padbad/整片备份。

### 整片写（独立页）

256 MiB 的整片 pad dump 和 页数×(2048+OOB) 的 pad+OOB dump 不用手动切：左栏「整片写」页按文件长度认出整片，用 `/api/state` 的几何加**原厂分区表**切成每片 ≤16 MiB 的请求，按分区偏移升序「一键刷写」。offset 只有按原厂表解释才指对东西——页面固定按原厂表切片，与左栏当前选的表无关；分区按原厂 DTB 顺序列出，名称后标 `mtd` 编号（`whole（mtd0）` 是整片视图，`GN25L95_datas（mtd14）` 是校准块），env 是 boot 子区、不单独占 mtd。默认**整段跳过 boot 分区**（`0x0..0x200000`：BTL `0x0..0x20000` + U-Boot 代码 `0x20000..0x180000` + env `0x180000..0x200000`）——env 是每机数据（MAC、mtdparts、bootcmd），整块读写放在「bootweb 与 env」页，不随整片写；只有用 `--allow-uboot-write code|all` 编译的固件才在 `/api/state` 报 `can_uboot_write=true`（并给出 `uboot_write_mode`），此时「同时写入 boot 分区」勾选框可用，勾上后起点按档位取：`code` 档 `0x20000`（BTL 保持设备原样）、`all` 档 `0x0`；默认锁定的构建该框灰色禁用（三档差别见上文「需要写 U-Boot 区？」）。页面把每个分区减去保护区后的块区间排进计划：同一块只写一次，任一分区失败立即停止，已完成的保持、后面的不动。整段包含保护区的请求（老接口、手工拼的 URL）在第一次擦除前被拒绝。

### 分区卡片：解锁、逐分区进度

镜像覆盖到受保护区时（典型：`code` 档下恢复 2 MiB 的 `boot` 整分区备份），页面先报出要跳过的区间（`0x0-0x20000`）和「不擦不写、保持设备原样」，确认后才从保护区之后切请求：BTL 用设备原来的，U-Boot 主体与 env 用镜像里的。设备端对任何包含保护块的请求仍是整段拒绝（擦除前就返回）。

右栏每个分区一张卡片：mtd 编号与名称、容量、物理偏移、是否固定偏移、镜像选择、恢复模式与刷写按钮，镜像大小判别即时显示；进度就在这张卡片自己的刷写按钮下面一行（`上传 3.2 / 6.0 MiB`、`写入 0x4300000 · 分片 2/3`、`完成：写 6.0 MiB`），没有全局状态条，也没写过的卡片不留空行。整片备份只在「整片写」页使用——每张卡片只写自己选的文件，一张卡片一次刷写。

- 只有 `boot` 默认灰显，点击卡片并确认危险提示后才在本页会话内解锁；解锁只放行这段里的非保护块（即 env），`0x0..0x180000` 仍由设备端拒绝；
- 批量恢复只有「整片写」页一种（按原厂表升序、失败即停）；分区页按卡片逐张写，设备端没有批量事务。

原厂表十五张卡片常显（原厂机就是靠逐个分区救回来的），没有高级模式；ZWRT 表默认只给 `kernel1` 一张卡，其余收在「分区刷写」标题右侧的「高级模式」里（`localStorage` 记住）。不带文件选择器的「重建 UBI」卡不在这一页——它写的是设备自己生成的空 UBI，属于整片系统操作，放在「系统刷写」页最后一张。

### 实测：本机的坏块与 OOB 布局

一次真实冷启动的几何和坏块与整片 dump 逐项对得上：

```
nand_base: Toshiba TC58BVG1S3HTA00 256MiB 3.3V 8-bit
nand_base: 256 MiB, SLC, erase size: 128 KiB, page size: 2048, OOB size: 64
denali-nand-dt nand@01000000: chosen ECC settings: step=512, strength=4, bytes=8
Bad eraseblock 446  at 0x0000037c0000
Bad eraseblock 1536 at 0x00000c000000
Bad eraseblock 1537 at 0x00000c020000
```

| 坏块 | 绝对偏移 | 落在 | 分区内偏移 |
|---|---|---|---|
| 446 | `0x37c0000` | kernel1 | +`0x15c0000`（第 174/256 块） |
| 1536 | `0xc000000` | plugin_data | +`0x2400000`（第 288/792 块） |
| 1537 | `0xc020000` | plugin_data | +`0x2420000`（第 289/792 块） |

内核槽是**紧凑写**的（有实测证据）：dump 里 kernel1 的 FIT 内容一直写到比容器长度多 `0x20000` 的位置，差值正好是跳过的 446 号块。spare 布局：`0..1` 出厂坏块标记（好块 0xFFFF）、`2..33` 32 B ECC、`34..63` 空闲。`--bb=padbad` 导出的 OOB 备份里坏块连 spare 都是 0xFF，没有名册，真正拦住坏块的只有设备自己的表。恢复 `boot` 会连 `env` 一起还原，原厂 dump 的 bootcmd 指向 `kernel0`，恢复后 bootweb 不再自动启动，要重新写入 bootcmd 或从串口进入。

### bootcmd 编辑器与自检

`GET /api/bootcmd` → 文本框 + 本块 CRC 结论 → `POST /api/bootcmd`（纯文本 ≤1024 字节、可打印 ASCII、不允许换行）。设备端 `bw_env_set()` 读前 64 KiB 解析变量表，就地替换/追加 `bootcmd=`，其余变量（`ethaddr`、`mtdparts`、厂商项）逐字节保留；坏块按原厂 `nand_read_skip_bad` 的语义跳过、后面的好块前移，只剩尾部补 0。CRC 按这个紧凑后的 512 KiB 镜像算，只擦写逻辑首块对应的那个物理好块（首块已坏时就是第二块），其余好块原样保留；最后按同样的前移顺序整块回读校验；块 CRC 本来就不对、值非法、写闸未开时拒绝。这是唯一会写 `env` 的日常操作，入口在左栏「bootweb 与 env」页；整块 512 KiB 的 env 备份/刷写收在同一页的「高级模式」里。

env 是 `0x180000` 起的 512 KiB 单副本（CRC 覆盖整块、无 envver、无副本序号），原厂 15 条变量顺序为 `baudrate`、`bootargs`、`bootcmd=zxboot`、…、`stdout`。`/api/env-repair` 对两套 SG350H 布局直接拒绝：旧机型的 128 KiB 双副本修复模板不能套用到这块单副本 env 上。

设备会在开机、`POST /api/bootcmd` 之后、`/api/upgrade` 完成之后各读一次 bootcmd（不进状态轮询），先粗判值里是否同时含 `nand read 0x93000000` 与 `bootm 0x93000000`（设备端只回答“有没有链”，地址由页面解析）。缺命令时卡片上方出黄色横幅和「补上启动命令」按钮；按钮**重新读设备上的当前值**，再按完整判据检查地址（升级窗口内、128 KiB 对齐且等于目标地址）、`bootm` 与读长度（按当前选中镜像大小，最小 `0x80000`，超过按 128 KiB 向上取整）。地址不同或读长度旧了只替换这段；只有半截 `nand read` 缺 `bootm` 时补成完整链；完全没有链才前置 `nand read 0x93000000 <目标> <读长度>; bootm 0x93000000; <原命令>`。写入前确认完整文本，新命令在前、原命令兜底，bootweb 镜像坏了仍会回到系统。没选镜像文件时保留链里已有的合法读长度，避免把已装的大镜像截成 512 KiB。

### 刷写 `others` 前先看 bootweb 窗口

写 `others` 就等于写 bootweb：很多人手上的 `others` 备份来自没装 bootweb 的机器，那 4 MiB 要么全 0xFF、要么全 0x00。选文件时页面从文件里精确取出将要落到 `0x4300000` 的 4 MiB（`blankBytes()` 跳过 OOB spare），全 0xFF 或全 0x00 就出警告：会刷掉 bootweb，但本页不受影响（服务从 RAM 运行），重启后回不到本页，需到「bootweb 与 env」页重刷；可选「同时恢复 bootcmd」——从当前值里剪掉 `nand read … 0x4300000` 与紧随的 `bootm 0x93000000`（两句必须一起剪），剪空了用该表默认命令（原厂 `zxboot`；ZWRT `mtd read kernel1 …; bootm …`）。判定只看将要落盘的字节，不读设备现有 flash。

### 重建 UBI（系统刷写页的一张卡）

卡片在「系统刷写」页最后一张，ZWRT 表下始终列出（和「清空配置」并列：两者都不换固件，它更彻底），设备不是 ZWRT 布局或没有擦写回调时按钮禁用并在旁边写明原因，而不是整块消失。确认后 `POST /api/ubi-reset`，设备先回 `202 {"ubi":"accepted"}` 再在服务循环里执行，阶段 `ubi` → `ubi-done`/`ubi-failed`。按 `ubiconcat0`（32 MiB @`0x200000`）+ `ubiconcat1`（179 MiB @`0x4c00000`）逐 PEB 重放：每个好 PEB 写 `UBI#` EC 头，layout volume 只放拼接区头两个好块，坏 PEB 跳过并计数（`/api/state.ubi_skipped`），回读两段头部 `UBI#` 才算成功。`kernel1` 不碰；重建后必须重启，首启的 `ubimkvol` 会新建 `rootfs_data`，此时系统是空的。原厂 14 分区表下没有这张卡：那里的 `0x200000` 是 `kernel0`、`0x4c00000` 起是活着的系统，重建等于擦掉系统。

### bootweb 自升级

`POST /api/upgrade`：校验 uImage 头（magic/头 CRC/长度/load=ep=`0x93000000`/数据 CRC/type）→ 从目标地址起**紧凑写入**（坏块跳过）→ 按同样好块顺序整块回读 SHA256。默认目标是 `0x4300000`（bootcmd 默认加载的地址）；高级模式勾选框在「bootweb 与 env」页右上角，勾上才显示目标地址输入框、并打开 env 块备份与刷写；`POST /api/upgrade/<十进制地址>` 可选窗口内任意地址，未对齐自动**向上**取整到下一个 128 KiB 块首（页面地址框显示的就是实际写入值；低于下限、超出上限或不是十六进制时同样改到最近的合法值，并在括号里说明原因），下限 `0x4300000`，**上限按所选镜像动态算**（`0x4700000 − 镜像占用块数×128 KiB`），未选镜像时不显示上限；写入本身不动 bootcmd，窗口内好块不够时拒绝并提示换地址。没有暂存副本：写失败或中途断电后目标 unusable，须 TTL + tftp 恢复（见 `docs/INSTALL-SG350H.md`）。执行放在服务主循环里，浏览器断开不中断；阶段 `upgrade` → `complete` → `upgrade-done`，失败为 `upgrade-failed`。页面「升级后自动检查并补上 bootcmd」**默认勾选**：升级完成会读当前 bootcmd，按完整判据检查地址（升级窗口内、128 KiB 对齐且等于目标地址）、`bootm` 与读长度（按所选镜像大小，最小 `0x80000`，超出按 128 KiB 上取整）。链不存在就按目标地址和读长度前置；地址不同或读长度旧了只替换该段；只有半截 `nand read` 时补成完整链；地址和长度都对则一个字节都不写。本浏览器**第一次真正要写时会把完整命令弹出来确认一次**（`localStorage` 记住已确认，之后直接写；取消则只记日志、env 不动），CRC 异常时一律拒写。

### kernel0 引导替代方案（bootcmd 保持 `zxboot`）

除默认的 `others` + 改 bootcmd 方案外，仓库另带一条**不改 env** 的打包路径。`tools/mk_sg350h_kernel0_img.py` 把 bootweb 打成 `ZTE 480B 头 + FIT`，load/entry 仍是 `0x93000000`，并同时发布 `conf@133`、`conf@00080002` 等 10 个配置名，zxboot 按板型 VID 拼出的 `#conf@...` 都能命中同一载荷。FIT 节点用 `type=firmware` + `os=u-boot`：原厂 bootm 的 `fit_image_load()` 只接受 kernel/firmware/kernel_noload，随后按 `os=u-boot` 分派到 `do_bootm_standalone()` 跳到入口。产物填满 kernel0 前 2 MiB 或 4 MiB，ZTE 头的 kernel CRC 覆盖整段填充区。

```bash
python3 tools/mk_sg350h_kernel0_img.py --reserve 2m   # out/bootweb-sg350h-kernel0-2m.img
python3 tools/mk_sg350h_kernel0_img.py --reserve 4m   # out/bootweb-sg350h-kernel0-4m.img
```

kernel0 与 ZWRT 的 `ubiconcat0` 重叠，必须先让位。`tools/patch_sg350h_dtb_reserve.py` 原地改 `sg350h-inner.dtb`（SPI 与 NAND 两套分区、两处 concat 都改，文件大小不变）：

```bash
python3 tools/patch_sg350h_dtb_reserve.py --reserve 2m
python3 tools/patch_sg350h_dtb_reserve.py --reserve 4m
# 2m: ubiconcat0 = 0x400000/0x1e00000, ubi size = 0xd100000
# 4m: ubiconcat0 = 0x600000/0x1a00000, ubi size = 0xcf00000
```

刷入 DTB 后必须重建 UBI（分区几何变了），再把镜像写到 kernel0 头部：

```text
nand erase 0x200000 <0x200000 或 0x400000>
tftpboot 0x93000000 bootweb-sg350h-kernel0-<2m|4m>.img
nand write 0x93000000 0x200000 <0x200000 或 0x400000>
```

`bootcmd` 保持原厂 `zxboot`，`BootImageNum` 必须为 0。当前 bootweb 在无恢复请求时只是返回；若由 zxboot 直接拉起，返回后 bootcmd 已结束，会停在 U-Boot 提示符。因此这条路径要真正可用，还需要让 bootweb 在超时后自行引导 kernel1 的 ZWRT（或把 FIT 配置改成按顺序执行 bootweb → kernel1 的 script）；本仓库当前提供的是**打包与让位工具**，不含该启动链改造。

## 已知限制

1. **真机 bring-up 未做**：`gd` 是否落在 `0x9E000000..0xA0000000`、RX hook 结构扫描是否命中、`mtd_info` 的 `_erase(0x70)` / `_write_oob(0xa0)` 偏移，只能在板上首次刷写时用串口确认。
2. **原厂 14 分区整片还原未实现**：`sg350h-stock` 表只接受「无根的 ZTE 单槽包」（内存系统，写 kernel0）；原厂固件本身由 14 个独立分区镜像组成，这套还原格式和写入器还没有。ZWRT 布局的整包写入已经实现。
3. **并口 NAND 写路径待真机复验**：读路径两家语义一致，但 `nand_base` 的 ECC 放置与 SPI-NAND 的片内 ECC 不同。
4. **未接受的形状**：4 KiB 页/256 KiB 块、128 MiB SKU。
5. 原厂 kernel0 的整机 FIT 内嵌 6 个 flat_dt，包级 DTB 提取只接受单个 flat_dt，这类 FIT 暂不能直接作包成员。
6. `tools/page.py` 的预算检查在服务端跑：预算一超表现是「页面 500」，改页面后先 `python tools/page.py > /dev/null` 过一遍。
7. 本机 Windows 上 `test_bootweb.HttpTests` 的两个 loopback 用例（`test_disconnect_after_confirmation_continues_once_and_status_stays_available`、`test_real_loopback_server_upload_fail_and_locked_confirm`）会在 `recv_into` 报 `WinError 10053`；干净基线同样复现，属本机网络/防火墙环境，其余 202 项通过。`tools/verify.py` 因此会把 `offline_pass` 记为 `false`。

## 源码与文档

- `src/`：校验、任务、HTTP、擦写及按键入口逻辑。
- `include/`：平台与 NAND/原始以太网接口。
- `adapter/`：开发入口、链接脚本、lwIP 桥和 SG350H 运行时发现适配。
- `web/`：`index.html`（结构）、`app.css`、`core.js`（切片/格式判别的纯函数）、`app.js`（DOM 与上传）。设备没有文件系统、CSP 只允许内联，所以 `tools/page.py` 构建时把四者折成一个文档嵌入固件；`core.js` 同时被 `tests/page_slice.js` 直接在 node 里对真实分区表跑切片算术。
- `tools/`：构建、校验、镜像打包、页面折叠与本机预览。
- `tests/`：合成更新包、内存 NAND、原生 HTTP 与真实 lwIP 的内存测试（204 项；本机 Windows 上 202 项通过，2 项 loopback 受环境限制，见「已知限制」）。
- `docs/INSTALL-SG350H.md`：安装背后的分区、坏块、写入策略与回退分析（命令速查见本文「安装指南」）。
- `docs/bootweb-layout-sg350h.svg`：分区与 bootweb 占位图。
- `docs/SAFETY-AND-FORMATS.md`：固定布局、格式与写入保护。
- `docs/HARDWARE-TESTS-AND-ROLLBACK.md`：实机门槛、备份及串口回退约束。
- `WORKLOG-2026-12-03.md`：当天完整工作记录（事实、能力、页面、验证、遗留）。

bootweb 自有代码按 GPL-2.0-only 提供；lwIP 继续遵循其 BSD-3-Clause 许可，见 `LICENSES/lwip.txt`。厂商 dump、IDA 数据库、构建产物、设备配置及原厂参数不纳入源码交付。
