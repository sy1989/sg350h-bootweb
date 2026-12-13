# SG350H bootweb

这是 ZTE SG350H（含 ZWRT 与原厂固件）的独立轻量恢复程序，从 RAM 运行（uImage 加载/入口 `0x93000000`），**不是可刷的 U-Boot**。固件只有一种：默认就编出的设备构建，擦写回调始终在里面。写入按保护区、写窗口和运行时指纹门禁 fail-closed。

已于 2026-12-05 在真机完成 bring-up 与全链路验证：网络入口、整包/单槽刷写、UBI 全量与增量刷写、env 编辑、bootweb 自升级均实测可用。本文按顺序回答五个问题：**怎么刷 → 怎么进 → 怎么使用 → 怎么编译 → 技术细节**。

## 一、怎么刷（安装 bootweb）

两种装法，按机器当前状态选：

| 方式 | 适用 | 需要 |
| --- | --- | --- |
| boot 模式（U-Boot 控制台 + TFTP） | 任何状态：原厂固件、ZWRT、系统已经起不来 | 3.3V USB-TTL、网线、电脑上的 TFTP 服务 |
| 原厂分区可写时 telnet 安装 | `boot`、`others` 确实可写（解锁 DTB 的固件），系统能正常启动 | root shell，不用拆机接串口 |

两条路写的是同一样东西：把 `out/bootweb-sg350h.img`（当前 512 KiB）放到 `others` 尾部的 `0x4300000`，再把 `bootcmd` 指过去。镜像只有这一种，没有现成的就先按下面「怎么编译」生成。

### 方式一：boot 模式安装（U-Boot 控制台 + TFTP）

准备：

- 镜像 `out/bootweb-sg350h.img`；长度看 `tools/mk_sg350h_img.py` 的输出或 `ls -l`，最小 `0x80000`。
- 3.3V USB-TTL，只接 `GND`/`TX`/`RX`（TX↔RX 交叉），**不接 VCC**；串口 `115200 8N1`，流控 None。
- 电脑有线网卡设 `192.168.1.100/24`（网关可空），TFTP 服务放行 UDP 69，镜像放 TFTP 根目录，网线接光猫 2.5G 口。
- U-Boot 默认 `ipaddr=192.168.1.1`、`serverip=192.168.1.100`；不一致就按 `printenv` 的结果 `setenv`。
- **断电后等 5 秒以上再上电**：关机后立刻开机，lan1 的 GPY211C 电源没放干净、等同于 warm reset，U-Boot 自己的 `ping`/`tftpboot` 会一边打印 `Loading:` 一边卡死（实测必现，等一会儿就正常）。刷机前先确认 `=>` 下 `ping 192.168.1.100` 有回包，再 `tftpboot`。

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
   串口打印 `[bootweb] window open: ...`、MAC 和 token 后，浏览器打开 `http://192.168.1.2/`。
6. 页面能打开、「自检」正常，再写 bootcmd（页面「bootweb 与 env」或串口二选一）：
   ```
   setenv bootcmd 'nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot'
   saveenv
   ```
   `; zxboot` 是兜底：10 秒窗口内没人访问 `/recover`、也没按住 Reset 3 秒，就继续启动原系统。镜像超过 512 KiB 时，把 `nand read` 的长度一起改成实际值（128 KiB 对齐）。
7. 断电重启验证：开机后 10 秒内访问 `http://192.168.1.2/recover`，或按住 Reset 键满 3 秒，或在串口敲任意键，然后打开 `http://192.168.1.2/` 进页面；错过窗口就照常启动系统，下次再试。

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

## 二、怎么进（进入 bootweb 页面）

设备端 `192.168.1.2:80`（编译期可用 `--ip`、`--port` 修改，故意避开厂商 U-Boot 的 ipaddr），电脑设静态 `192.168.1.3/24`。**只有一个**时间参数：`--window-ms` 默认 `10000`（开机后的启动窗口，`0` 关闭自动窗口）。按住 Reset 满 3 秒是固定判定（`BW_RESET_HOLD_MS`），不是第二个窗口，也不需要参数。

| 入口 | 行为 |
|---|---|
| `bootm 0x93000000`（bootcmd 写法） | 开机后开**一个 10 秒窗口**：网络先起来，窗口内任意时刻 `GET /recover`、按住 Reset 满 3 秒、或在串口敲任意键都能激活服务；其它请求一律 403 且不延长窗口。激活后常驻到重启（刷机不会被计时器掐断）；窗口到点无人触发则返回，bootcmd 继续启动系统 |
| 窗口内按住 Reset 3 秒 | 与 `/recover` **并行**：按键在网络轮询钩子里采样，10 秒内任意时刻开始按都算。窗口到期时只要 Reset 还**按着**，就继续等它按满 3 秒，不会因为时间到把这次按键丢掉（例如第 8 秒按下、第 11 秒按满也算）；中途松手则放弃、窗口照常结束。激活后直接访问 `/` 就是页面，不需要 `/recover` |
| 窗口内串口敲任意键 | 与上面两条**并行**：bootweb 直接轮询 UART 状态寄存器（`0x10d0d014` FR bit4，厂商 U-Boot 串口例程实测布局；DR 在 `0x10d0d004`），收到一个字节就立即激活服务，比 Reset 长按更快。窗口开启瞬间会先排空 RX，启动命令残留的回车不会被误当成按键。日志 trigger 为 `uart-key` |
| `bootm 0x93000000 serve` | 常驻服务，TTL 手动进入，不设窗口 |

日常进入就三步：设备上电 → 开机 10 秒内浏览器开 `http://192.168.1.2/recover`（或按住 Reset 满 3 秒、或在串口敲任意键，然后直接开 `http://192.168.1.2/`）→ 页面出现。错过窗口就照常启动系统，断电重试即可，没有副作用。

从 ZWRT 里 `reboot` 进来的那次，窗口会晚一点才开：bootweb 要先等 lan1 的 PHY 和铜缆链路起来（见下一节），串口打出 `window open: ...` 之后再开始计 10 秒；所以按 Reset 或开页面都请从**看到 `window open` 那一行**算起，而不是从上电算起。

窗口内 ICMP 由 lwIP 应答，`ping 192.168.1.2` 可先确认设备在线。`POST /api/boot`（页面「启动已安装系统」）不写 flash、不重启，直接把控制权交回 bootcmd。

进门来源会写进日志，方便调试：串口与 `GET /api/log` 都有 `[bootweb] entry: /recover (HTTP) (Reset hold 3000 ms, window 10000 ms)`（Reset 键进入时 trigger 是 `reset-key`，串口按键是 `uart-key`，TTL `serve` 是 `serve`），`/api/state` 的 `entry` 字段和页面「设备信息」的「进入方式」也显示同一个结论。

Reset 键：gpio0 line0 = pinctrl pin14，mux 在 `0x10e20000[30:29]`（GPIO = 01），DATA 在 `0x10d10014` bit0（低 = 按下）。厂商 U-Boot 从不使用这个键，开机时该字段是 `00`，所以窗口期间做一次「读原值 → 写 01 → 读回校验 → 每次网络轮询采样 → 窗口结束写回原值」，只碰这 2 位，**不写 DIR 和输出寄存器**；claim 读回校验失败只关闭按键触发，`/recover` 仍可用。日志会打印 `[bootweb] reset: mux=xxxxxxxx ... data=xxxxxxxx`，那一行就是这套映射的现场证据。

注意：设备进入 ZWRT 系统后会从 DHCP 拿地址（实测常见是 `192.168.1.2` 或由上级路由分配），bootweb 窗口期间固定 `192.168.1.2`。

### 从 ZWRT 里 `reboot` 进入与 lan1 的 PHY

lan1（2.5G，GPY211C）是**上一手怎么关机决定成败**的那个口，三种上电方式并不等价：

| 上电方式 | 实测残留状态 | 结果 |
|---|---|---|
| 断电冷启动（断电等几秒） | `local-reset 0x10e10070 = 0x1333`、PHY7 `BMCR = 0x3040`（上电、AN 已开） | 厂商 U-Boot 的 `gpy211 init` 一配就 link up，窗口内可进 |
| ZWRT 里 `reboot`（warm reset） | `0x1313`（serdes tx 复位还按着不放）、`BMCR = 0x3840`（bit11 = 掉电，Linux `phy_power_off` 留下的） | 厂商 init 只写 profile、不负责上电，串口全程 `mac N link down`、没有一条 `phy status changed`，lan1 不通 |
| 关机后**立刻**上电 | 等同于 warm reset：电源没放干净，PHY 没真正掉电复位 | 连 U-Boot 自己的 `tftpboot` 都卡在 `Loading:`，无法刷机 |

所以 bootweb 在自己建网络之前，先按**测出来的**两个残留位做修复，修完再让厂商 init 去扫端口：

1. `local-reset 0x10e10070` 的 bit4/bit5（DT 的 serdes rx/tx 复位）不全为 1 时，读改写置回 `0x30`（实测 `0x1313 -> 0x1333`），等 20 ms；
2. PHY7 `BMCR` bit11（掉电）为 1 时，经 MDIO 控制器写 `0x8000` 软复位，**读回验证**（实测回到 `0x3040`），再重跑 U-Boot 的 `gpy211_init` 把厂商配置写回去；
3. **等铜缆侧真正 link up 之后**才调厂商 `eth->init`。

第 3 步的顺序是关键，也是最初几版失败的真正原因：厂商端口启停是**边沿触发**的（扫描看到「phy status changed」才 `port_enable`，看到 down 才 `port_disable`）。如果 init 在链路还 down 时跑，lan1 的端口会被关掉；之后 serdes 才升到 2.5G，再扫描时状态「没有变化」，于是没有任何代码去重新打开它 —— 串口上是「`mac 4 phy status changed: 2.5G full-duplex` 但 rx 一直是 0」。冷启动之所以没有这个问题，是因为 U-Boot 的 `Net:` 阶段早就把链路拉起来了。等待上限由 `--copper-wait-ms` 控制（默认 20 s，`0` = 不等）。

串口会打印这段的现场证据（只在发现异常时动手，冷启动打 `healthy, untouched`，一个字节不改）：

```
[bootweb] probe: mdio-status=0x00000000 topcrm-44=0x00000311 local-reset-70=0x00001313
[bootweb] probe: phy7 r00=0x3840 r01=0x7949 r02=0x67c9 r03=0xde10 r04=0x0de1 r05=0xcde1 r09=0x0200 r11=0x0000
[bootweb] revive: reset70=0x00001313 bmcr=0x3840 -> repairing
[bootweb] revive: serdes rx+tx reset released 0x00001313 -> 0x00001333
[bootweb] revive: BMCR after reset=0x3040
 gpy211 init OK! mdio:mdio1
[bootweb] revive: gpy211 init re-run
[bootweb] revive: phy link up after 0x1f40 ms bmsr=0x796d r11=0x0004
```

判读要点：`BMCR` 回到 `0x3040` 说明 PHY 真的出来了（这是读回来的值，不是自己打印的结论）；`BMSR` bit2 与 `r11` bit2 是链路证据；`topcrm-44` 实测冷热都是 `0x311`，所以 serdes 时钟门从来不是问题。另注意串口里的毫秒数是**十六进制**且不带 `0x`（`1388` = 5000 ms）。

MDIO 与寄存器的读法是绕过厂商 wrapper、直接驱动 MDIO 控制器（`0x14f02000`，`+0x04` 写、`+0x08` 读、`+0x10` STATUS、`+0x14` CONTROL），因为那个 wrapper 的返回值恒被清零，用它写等于盲写。布局取自内核 `250-mdio-zx279133.patch`；`--probe-only` 编译只读不写的探针版，用来看冷/热启动的差异。

窗口侧还有一条配套规则：`--link-wait-ms`（默认 `30000`）允许窗口在「还不可能收到包」时顺延，最多顺延这么多，链路一通就恢复正常计时；`0` 则退化为固定窗口。它只是给链路留余地，**不能**把永远不 up 的口变成 up —— 那种情况要靠上面的 revive，或者按住 Reset 3 秒硬进。另外端口重扫（`bw_eth_rescan_ports`）在窗口期间一直跑着作兜底，收帧或端口转发即停。

### 网络静默构建 `--reset-only`

默认镜像在开机窗口里就已经把网络建起来（`eth_init` → GPY211C revive → lwIP → RX hook），这样 `/recover` 和 Reset 长按两条路都能立刻服务。若现场反馈 bootweb 影响 2.5G，可用 `python tools/build.py --reset-only` 生成**网络静默**镜像（产物 `out/bootweb-sg350h-resetonly.img`，不覆盖默认镜像）：

- 开机只跑只读的 `bw_vendor_probe()`（读 NAND/U-Boot，不碰 PHY），然后进入 `--window-ms`（默认 10 秒）的窗口，**这段时间完全不建网络**：不 `eth_init`、不 revive GPY211C、不启 lwIP、不挂 RX hook。此时 `p->poll` 仍是 `bw_no_poll`。
- 窗口内直接轮询 Reset GPIO（`0x10d10014` bit0，低有效；只改 pinmux 的 2-bit 字段并验证回读，退出恢复原值，不碰 DIR/输出寄存器）。满 3 秒才 `bw_vendor_net()` 建网络并进服务，且进服务后窗口时长视为 0（一旦由按键触发就服务到重启）；超时或按键未达 3 秒则原样返回 U-Boot，lan1 保持厂商 U-Boot 留下的状态交给内核 —— 这正是 `mxl-gpy` 的 `soft_reset` 期望接管的输入。
- 这个构建**没有 `/recover` 网络触发**：窗口里没有监听，网页自动进不去。要进服务可以按住 Reset 3 秒、**在串口敲任意键**（和 Reset 并行，同样不碰网络），或从串口 `nand read …; bootm 0x93000000 serve` 强制进（后者与默认构建一样会建网络）。
- 串口窗口提示从 `GET /recover, or hold Reset …` 变为 `reset-only window: … ms (no network) -- hold Reset … ms or press any key to start service`；超时打印 `no hold, continuing boot (network untouched)`。据此可确认跑的是静默镜像。
- 窗口期间用面板上**「注册/光信号」那颗双色指示灯**做跑马灯：它在**绿(注册) / 红(光信号) 两种颜色间交替**快闪（250 ms 换一次颜色）。硬件上是同一颗灯，绿色对应 PON、红色对应 LOS（`gpio3.15` / `gpio2.2` 分别驱动两种颜色，都只写各自的 SET/CLEAR 单 bit，退出时恢复原电平）。看到进服务的瞬间快闪三次后熄灭；窗口结束或超时则熄灭并恢复。这是网络静默版没有 ping 反馈时的可视化提示。
- 刷写方式与默认镜像相同（同一个 bootweb 分区 `0x4300000`，`nand write` 0x80000），只是换 `.img` 文件；bootcmd 不用改。

## 三、怎么使用（页面功能）

页面左栏六个页：**系统刷写**、**分区刷写**、**内存引导**、**整片写**、**bootweb 与 env**、**自检**，是同一文档的显示切换，切回来时文件选择、日志都还在。侧栏按「恢复功能 / 高级功能 / 系统」分组：系统刷写、整片写属恢复功能，分区刷写、内存引导、bootweb 与 env 属高级功能，自检属系统。ZWRT 表（bootweb 装完就是这个布局）下「系统刷写」排在「分区刷写」上面，并且就是打开时停在的页；原厂表保持「整片写 → 分区刷写 → 系统刷写」的顺序、默认停在「分区刷写」。「NAND 布局」下拉在六个页里都常驻最上面（它决定写入按哪张表校验），只有下面的分区列表属于「分区刷写」页（列表按 `mtd1（boot）` 的写法排，mtd 编号在左成列、名称在括号里，点一下跳到对应卡片；卡片上仍写 `boot（mtd1）`，因为读卡片先看分区名）；选中 ZWRT 表时「整片写」按钮不出现（那一页固定按原厂表切片）。左栏顶部切换三张表：跟随设备 / 原厂 14 分区 / ZWRT 7 分区。`GET /api/layouts` 一次取回两张表。

所有写操作成功后页面顶部会出现**绿色成功横幅**；开始新写入时自动清除。操作失败时横幅显示红色错误原因。

### 系统刷写（最常用）

「系统刷写」页有三张卡，越往下越彻底，都不碰 U-Boot 区：

1. **刷临时内存系统**——无 UBI 单槽包（`rootsz=0`，如 initramfs/过渡固件）：只写启动槽，ZWRT 写 `kernel1`，原厂写 `kernel0`，**UBI 一个字节不动**。适合保留现场做诊断。收带 480 B ZTE 头的槽镜像，也收 OpenWrt 直接产出的**裸 `.itb`**——写槽前自动补上槽头（zxboot 读槽要先校验头的 magic 与 FIT CRC，且只从 `+0x1e0` 取 FIT）。
2. **刷正式系统**——有 UBI 的 squashfs-sysupgrade tar 或带根的单槽包：只有卷表与本工具布局一致才只重写 `rootfs` 并释放旧 overlay，否则自动整片重建 `ubi0`；「强制擦除重建」默认不勾选（卷表一致才只换 rootfs，不一致自动整片重建）；按官方顺序先写启动槽、再写 UBI，写完按内核视角回读自检。增量收缩（新 rootfs 比旧卷表小）时复用卷表，并把最后一块真数据 LEB 填充成整块——内核 `validate_vid_hdr` 要求 static 卷 `used_ebs-1` 之前的每个 LEB 都满块，否则报 `bad data_size` 拒 attach（2026-12-05 真机坐实的变砖根因，见「技术细节」）；卷表由 `ubimkvol` 建的 dynamic 卷或形状不兼容时自动降级为整片重建。
3. **清空配置**——只释放映射过的 overlay 块，等价 factoryreset，不动 `rootfs` 卷，不换固件。

> 没有「重建 UBI」功能：ZWRT sysupgrade 的 rootfs 就在 UBI 的 `rootfs` 卷里（`kernel1` 的 FIT 只有内核与 DTB，没有 ramdisk），把 ubi0 格式化成空 UBI 会连根文件系统一起擦掉，内核起来后无处挂载 `/`，只能回 bootweb 窗口重刷。要恢复出厂请用「清空配置」。

诊断专用路由：`GET /api/audit` 按**真内核 attach 规则**审计当前 UBI（layout/卷表/image_seq/静态卷 data_size 形状），给出 `attach: ok` 或失败原因；`GET /api/dump/<偏移>/<长度>` 原始读 flash（≤0x8000，页对齐）。两者都只读，失败现场取证用。

### 内存引导（高级功能）

> **状态：2026-12-07 真机已验证可用。** 编译产出的 `*-initramfs.itb`（kernel + cpio.gz rootfs + dtb 都在 FIT 里）在 SG350H 上引导成功，进到 `Run /init` → `procd` → shell；手动 `tftpboot …; bootm` 与本页上传引导走同一条 `do_bootm` 路径，结果一致。注意 LAN 地址由**镜像构建**决定：普通构建是 `192.168.1.1`，CI 注入 `99-zz-debug-board` 的调试构建是 `10.10.10.21`，进去后用 `ip -4 a` 看实际地址。只收自带 rootfs 的 initramfs；rootfs 在 NAND UBI 里的 `sysupgrade.bin` kernel FIT 不适用。它不写 Flash，试错最坏结果是停在 U-Boot，断电重启即回到已安装系统。

同一个无根 FIT：**什么都不写 Flash**，把镜像留在 RAM 里直接跳进 Linux，掉电/重启自动回到已安装系统。诊断专用；直接收 OpenWrt 产出的裸 `.itb`（FIT 魔数在开头，不需要 ZTE 头——这条路径不经过 zxboot），带槽头的同款也认。`bootm` 地址运行时从 U-Boot 命令表校验定位（`name=bootm` + usage 字符串 + handler 落在代码窗口），校验不过就拒绝。首次使用请接串口确认内核起来，详见 `docs/INSTALL-SG350H.md`。

### 分区刷写与裸分区恢复

「分区刷写」只列真实分区：`env` 是 `boot` 尾部的 512 KiB 子区，不作为卡片出现，它的读取与整块写入都在「bootweb 与 env」页（bootcmd 单变量编辑也在那里）。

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
- **寿命耗尽块自动退役**：OOB 无坏块标记但整块读出全 0（或读失败）的块按坏块退役，与内核开机扫描的坏块表保持同步——这是增量刷写复用卷表不出 `-ENOSPC` 的前提；
- **固定偏移读的分区只收 padbad**（boot 里的 BTL/U-Boot 代码、others 的 tag 与 ZXICVID、tags、vid）：紧凑写会让坏块之后的内容前移，按固定偏移找数据的一方就找不到了；
- 写前擦除本片涵盖的全部好块，写后逐块回读 SHA256，保护区哈希审计照常；
- 单分区文件超过 24 MiB 上传缓冲时页面自动切片走同一套偏移接口；**skipbad 紧凑备份不能切片**（依赖整份镜像的坏块分布），超过上限只能改用 padbad/整片备份。

右栏每个分区一张卡片：mtd 编号与名称、容量、物理偏移、是否固定偏移、镜像选择、恢复模式与刷写按钮，镜像大小判别即时显示；进度就在这张卡片自己的刷写按钮下面一行（`上传 3.2 / 6.0 MiB`、`写入 0x4300000 · 分片 2/3`、`完成：写 6.0 MiB`），没有全局状态条，也没写过的卡片不留空行。

- 只有 `boot` 默认灰显，点击卡片并确认危险提示后才在本页会话内解锁；解锁只放行这段里的非保护块（即 env），`0x0..0x180000` 仍由设备端拒绝；
- 批量恢复只有「整片写」页一种（按原厂表升序、失败即停）；分区页按卡片逐张写，设备端没有批量事务。

原厂表十五张卡片常显（原厂机就是靠逐个分区救回来的），没有高级模式；ZWRT 表默认只给 `kernel1` 一张卡，其余收在「分区刷写」标题右侧的「高级模式」里（`localStorage` 记住）。

### 整片写（独立页）

256 MiB 的整片 pad dump 和 页数×(2048+OOB) 的 pad+OOB dump 不用手动切：左栏「整片写」页按文件长度认出整片，用 `/api/state` 的几何加**原厂分区表**切成每片 ≤16 MiB 的请求，按分区偏移升序「一键刷写」。offset 只有按原厂表解释才指对东西——页面固定按原厂表切片，与左栏当前选的表无关；分区按原厂 DTB 顺序列出，名称后标 `mtd` 编号（`whole（mtd0）` 是整片视图，`GN25L95_datas（mtd14）` 是校准块），env 是 boot 子区、不单独占 mtd。默认**整段跳过 boot 分区**（`0x0..0x200000`：BTL `0x0..0x20000` + U-Boot 代码 `0x20000..0x180000` + env `0x180000..0x200000`）——env 是每机数据（MAC、mtdparts、bootcmd），整块读写放在「bootweb 与 env」页，不随整片写；只有用 `--allow-uboot-write code|all` 编译的固件才在 `/api/state` 报 `can_uboot_write=true`（并给出 `uboot_write_mode`），此时「同时写入 boot 分区」勾选框可用，勾上后起点按档位取：`code` 档 `0x20000`（BTL 保持设备原样）、`all` 档 `0x0`；默认锁定的构建该框灰色禁用（三档差别见「怎么编译」）。页面把每个分区减去保护区后的块区间排进计划：同一块只写一次，任一分区失败立即停止，已完成的保持、后面的不动。整段包含保护区的请求（老接口、手工拼的 URL）在第一次擦除前被拒绝。

镜像覆盖到受保护区时（典型：`code` 档下恢复 2 MiB 的 `boot` 整分区备份），页面先报出要跳过的区间（`0x0-0x20000`）和「不擦不写、保持设备原样」，确认后才从保护区之后切请求：BTL 用设备原来的，U-Boot 主体与 env 用镜像里的。设备端对任何包含保护块的请求仍是整段拒绝（擦除前就返回）。

### 刷写 `others` 前先看 bootweb 窗口

写 `others` 就等于写 bootweb：很多人手上的 `others` 备份来自没装 bootweb 的机器，那 4 MiB 要么全 0xFF、要么全 0x00。选文件时页面从文件里精确取出将要落到 `0x4300000` 的 4 MiB（`blankBytes()` 跳过 OOB spare），全 0xFF 或全 0x00 就出警告：会刷掉 bootweb，但本页不受影响（服务从 RAM 运行），重启后回不到本页，需到「bootweb 与 env」页重刷；可选「同时恢复 bootcmd」——从当前值里剪掉 `nand read … 0x4300000` 与紧随的 `bootm 0x93000000`（两句必须一起剪），剪空了用该表默认命令（原厂 `zxboot`；ZWRT `mtd read kernel1 …; bootm …`）。判定只看将要落盘的字节，不读设备现有 flash。

### bootweb 与 env（bootcmd 编辑器）

`GET /api/bootcmd` → 文本框 + 本块 CRC 结论 → `POST /api/bootcmd`（纯文本 ≤1024 字节、可打印 ASCII、不允许换行）。设备端 `bw_env_set()` 读前 64 KiB 解析变量表，就地替换/追加 `bootcmd=`，其余变量（`ethaddr`、mtdparts、厂商项）逐字节保留；坏块按原厂 `nand_read_skip_bad` 的语义跳过、后面的好块前移，只剩尾部补 0。CRC 按这个紧凑后的 512 KiB 镜像算，只擦写逻辑首块对应的那个物理好块（首块已坏时就是第二块），其余好块原样保留；最后按同样的前移顺序整块回读校验；块 CRC 本来就不对、值非法、写闸未开时拒绝。这是唯一会写 `env` 的日常操作，入口在左栏「bootweb 与 env」页；整块 512 KiB 的 env 备份/刷写收在同一页的「高级模式」里。

env 是 `0x180000` 起的 512 KiB 单副本（CRC 覆盖整块、无 envver、无副本序号），原厂 15 条变量顺序为 `baudrate`、`bootargs`、`bootcmd=zxboot`、…、`stdout`。`/api/env-repair` 对两套 SG350H 布局直接拒绝：旧机型的 128 KiB 双副本修复模板不能套用到这块单副本 env 上。

env 全文另有只读文本视图：`GET /api/env/text` 返回剥掉 4 字节 CRC 头后的全部 `key=value`（NUL 转换行），可直接粘贴阅读；`POST` 回去会按 `bw_env_replace_block` 逐行校验后整块替换（CRC 覆盖变量区+零填充+尾部原样字节，写完回读校验）。

设备会在开机、`POST /api/bootcmd` 之后、`/api/upgrade` 完成之后各读一次 bootcmd（不进状态轮询），先粗判值里是否同时含 `nand read 0x93000000` 与 `bootm 0x93000000`（设备端只回答“有没有链”，地址由页面解析）。缺命令时卡片上方出黄色横幅和「补上启动命令」按钮；按钮**重新读设备上的当前值**，再按完整判据检查地址（升级窗口内、128 KiB 对齐且等于目标地址）、`bootm` 与读长度（按当前选中镜像大小，最小 `0x80000`，超过按 128 KiB 向上取整）。地址不同或读长度旧了只替换这段；只有半截 `nand read` 缺 `bootm` 时补成完整链；完全没有链才前置 `nand read 0x93000000 <目标> <读长度>; bootm 0x93000000; <原命令>`。写入前确认完整文本，新命令在前、原命令兜底，bootweb 镜像坏了仍会回到系统。没选镜像文件时保留链里已有的合法读长度，避免把已装的大镜像截成 512 KiB。

### bootweb 自升级

`POST /api/upgrade`：校验 uImage 头（magic/头 CRC/长度/load=ep=`0x93000000`/数据 CRC/type）→ 从目标地址起**紧凑写入**（坏块跳过）→ 按同样好块顺序整块回读 SHA256。默认目标是 `0x4300000`（bootcmd 默认加载的地址）；高级模式勾选框在「bootweb 与 env」页右上角，勾上才显示目标地址输入框、并打开 env 块备份与刷写；`POST /api/upgrade/<十进制地址>` 可选窗口内任意地址，未对齐自动**向上**取整到下一个 128 KiB 块首（页面地址框显示的就是实际写入值；低于下限、超出上限或不是十六进制时同样改到最近的合法值，并在括号里说明原因），下限 `0x4300000`，**上限按所选镜像动态算**（`0x4700000 − 镜像占用块数×128 KiB`），未选镜像时不显示上限；写入本身不动 bootcmd，窗口内好块不够时拒绝并提示换地址。没有暂存副本：写失败或中途断电后目标 unusable，须 TTL + tftp 恢复（见 `docs/INSTALL-SG350H.md`）。执行放在服务主循环里，浏览器断开不中断；阶段 `upgrade` → `complete` → `upgrade-done`，失败为 `upgrade-failed`。**注意：升级期间若已有上传待确认的任务（state 为 ready），必须先取消再升级**。页面「升级后自动检查并补上 bootcmd」**默认勾选**：升级完成会读当前 bootcmd，按完整判据检查地址（升级窗口内、128 KiB 对齐且等于目标地址）、`bootm` 与读长度（按所选镜像大小，最小 `0x80000`，超出按 128 KiB 上取整）。链不存在就按目标地址和读长度前置；地址不同或读长度旧了只替换该段；只有半截 `nand read` 时补成完整链；地址和长度都对则一个字节都不写。本浏览器**第一次真正要写时会把完整命令弹出来确认一次**（`localStorage` 记住已确认，之后直接写；取消则只记日志、env 不动），CRC 异常时一律拒写。

### 自检

「自检」页是**只读**的：`GET /api/diag` 在服务循环里跑一遍十项检查（mtd 入口与 OOB 几何、分区表连续性、BTL 指纹、env CRC、bootcmd 链、升级窗口 4 块好坏、计时器单调、同一块两次读取是否一致、栈与 `__bss_end` 的距离、上传缓冲是否越出 DRAM），不擦除、不写入、不改 env，所以 bootcmd 已经写坏、页面还没接上启动命令时照样能跑。设备只回 `level`（2 通过 / 1 提醒 / 0 失败）和一句说明，**页面只按 `level` 上色**，改文案不会把红的变绿；`ms` 是整轮耗时。**自检不会自动跑**：进入本页只显示按钮，点一次才发请求——这一页是唯一不点就碰硬件的入口，所以触发权留给操作者。另有一个**手动**项：`GET /api/key` 读 `0x10e20000` 的 pin14 mux 位、`0x10d10000` 的 DIR bit0、`0x10d10014` 的 DATA bit0，用来核对 Reset 键（松开读一次、按住读一次，两次结论不同即说明引脚与极性都对）。开机时该字段是 `00`，这条路由会像 gate 一样**临时**写 01、采样、立刻还原，返回里 `mux_orig` 是原值、`claimed` 表示确实切换过；写回不生效则报「读数无效」而不猜。它不加进自动自检，因为读的是 U-Boot 未必映射的寄存器，踩空会当场异常。

### 在电脑上预览页面

```bash
python tools/serve_demo.py --port 8088 --layout sg350h-stock
```

打开 `http://127.0.0.1:8088`。`--layout` 可选 `sg350h-stock`（原厂 14 分区）或 `sg350h`（ZWRT 7 分区）。此服务器只监听本机、没有设备后端，按 Ctrl+C 退出；`--simulate-writes --base-boot <完整已知基底备份>` 也只改电脑里的稀疏 NAND 模型，不写备份文件或设备。

## 四、怎么编译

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

只有这一种构建和一个镜像：擦写回调和只读读路径在同一份二进制里，能不能写由保护区、写窗口和运行时门禁决定，不由编译开关决定。产物是 `.build/bootweb-sg350h.bin`。

### 构建选项一览

`tools/build.py` 的全部选项。**不带任何开关**就是默认设备构建（锁定档，可刷）；下表按用途分组。所有路径都是相对仓库根目录。

| 选项 | 默认值 | 作用 |
| --- | --- | --- |
| `--zig PATH` | `.build/toolchain/zig-x86_64-windows-0.14.1/zig.exe`（Linux 为 `-x86_64-linux-…/zig`） | Zig 编译器路径 |
| `--lwip-dir PATH` | `.build/deps/lwip-2.2.0/src` | lwIP 源码树；只取 BSD 网络栈，不链板级驱动 |
| `--ip A.B.C.D` | `192.168.1.2` | 恢复服务地址；故意避开厂商 U-Boot 的 ipaddr，电脑可同时保留两个网段 |
| `--port N` | `80` | 恢复服务 TCP 端口 |
| `--window-ms N` | `10000` | 开机后的进入窗口（毫秒）；`0` 关闭自动窗口，只认 `bootm … serve`。按住 Reset 满 3 秒是固定常量，不随此值变 |
| `--link-wait-ms N` | `30000` | 窗口在「还收不到包」时最多顺延多少毫秒（给 lan1 的 PHY 协商留余地）；`0` = 固定窗口。窗口本身不变，只影响等待，见「从 ZWRT 里 `reboot` 进入与 lan1 的 PHY」 |
| `--copper-wait-ms N` | `20000` | 建网络**之前**最多等 lan1 铜缆侧完成协商多少毫秒；发生在窗口 arm 之前，只推迟 bootweb 出现，不占用按 Reset / 开页面的 10 秒。`0` = 不等。见「从 ZWRT 里 `reboot` 进入与 lan1 的 PHY」 |
| `--reset-only` | 关 | **网络静默**构建：开机只做只读 probe，不 init 网络、不 revive GPY211C、不挂 RX hook；在 `--window-ms` 窗口内纯 GPIO 轮询 Reset（满 3 秒）或 UART 按键（任意键），触发后才建网络进服务，否则原样交棒给内核（lan1 保持厂商 U-Boot 留下的状态）。窗口期用面板「注册/光信号」双色灯在绿/红间交替闪烁提示；`bootm 0x93000000 serve` 仍强制进服务。产物带 `-resetonly` 后缀，不覆盖默认镜像。见下文「网络静默构建」 |
| `--allow-uboot-write {code,all}` | 不加（锁定档 0） | 解锁 U-Boot 区，三档差别见下文；裸写参数等价于 `all` |
| `--sg350h-base SHA256` | 本机实测值 | 覆盖 `0x0..0x20000` BTL 指纹；指纹不符拒绝启动 |
| `--vendor-debug` | 关 | 串口打印 vendor attach 诊断（ethstate/ethinit/rxhook/poll 返回码）；仅诊断用 |
| `--unadapted` | 关 | 产出验证用的原生 ELF（adapter 一律硬停，**不可刷**），只有离线验证报告用 |
| `--host-only` | 关 | 只重建宿主测试库，跳过设备 ELF/镜像；配合下面的 `--test-*` 做纯离线测试 |
| `--test-core` | 关 | 重建合成 NAND 测试库 `bootweb-test.*` |
| `--test-net` | 关 | 重建内存以太网/TCP 测试库 `bootweb-net-test.*` |
| `--test-service` | 关 | 重建原生 HTTP 服务测试库 `bootweb-service-test-sg350h.*` |
| `--ubsan` | 关 | 只给宿主库加 UBSan trap；设备端不受影响 |
| `--sg350h` | — | 兼容旧命令保留的空开关，当前仓库只有这一块板，不加也一样 |

`tools/mk_sg350h_img.py`（把 `.build/bootweb-sg350h.bin` 包成 legacy uImage）：

| 选项 | 默认值 | 作用 |
| --- | --- | --- |
| `--bin PATH` | `.build/bootweb-sg350h.bin` | 输入二进制；打包其它档位时用对应产物 |
| `--elf PATH` | `.build/bootweb-sg350h.elf` | 从 ELF 头读取入口地址，可与 `--entry` 二选一 |
| `--out PATH` | `out/bootweb-sg350h.img` | 输出镜像 |
| `--load HEX` | `0x93000000` | uImage 加载地址，必须与 bootcmd 的 `nand read` 目标一致 |
| `--entry HEX` | 从 `--elf` 读 | 入口地址，一般不用改 |
| `--timestamp N` | `0` | uImage 头的时间字段；`0` 保证同样输入得到同样镜像 |
| `--name STR` | `bootweb-sg350h` | uImage 名称字段 |

镜像是 legacy uImage，load/entry `0x93000000`，最小填充到 `0x80000`（512 KiB，4 个擦除块），代码+页面超出时按 128 KiB 向上增长，bootcmd 的读长度按镜像实际大小自动写；`--sg350h-base <SHA256>` 可覆盖 `0x0..0x20000` BTL 指纹（默认取本机实测值，不匹配则拒绝启动）。页面「设备信息」的版本来自 `BW_VERSION`，构建时由 git 自动生成：`日期-短哈希[-dirty]`（工作区干净时无 dirty；真机取证转储等文件已在 `.gitignore`，不会再误标 dirty）。安装命令见「怎么刷」。

测试的构建目标与产物对应关系：`--test-core` 重建宿主执行器用的 `bootweb-test.dll`，`--test-service` 重建 `bootweb.dll` 与原生 HTTP 服务的测试 DLL——改了 `src/` 只重跑 `test_bootweb` 时记得两个都要建。

**没有第二条安装路径**：kexec 在这台机器上实测不通（`kexec_load` 是 `ENOSYS` 空桩；`kexec_file_load` 加载得进去，但 `-e` 卡在 BL31 的 PSCI `CPU_OFF`，新内核起不来），原先的 kexec 安装工具已删除。`tools/sg350h-kexec/` 现在只剩一个无副作用的 syscall 探针 `kprobe.c` 和结论说明，供换固件后复核。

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

## 五、技术细节

### 分区与 bootweb 占位

![SG350H 分区与 bootweb 占位](docs/bootweb-layout-sg350h.svg)

bootweb 住在 **others 分区尾部的 4 MiB 窗口 `0x4300000..0x4700000`**（others 起址 `0x4200000` 的 +1 MiB 处）。原厂在这段只写 others 开头的 120 字节 tag 和 `0x580000` 的 ZXICVID 块，中间 4 MiB 两套布局都不用，刷它不影响系统启动；反过来，恢复 others 时必须跳过这个窗口，否则运行中的恢复镜像会把自己擦掉。

#### 两套分区表（同一份镜像，运行时按 `0x200000` 首页内容识别）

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

**MTD 编号取自原厂 DTB 分区顺序**（`src/fdt.c` 的 `sg350h_stock()`，DTB 里 `whole` 是 mtd0），不是内部表的行号——env 是 boot 尾部的 512 KiB 子区，没有自己的 mtd。原厂 256 MiB 表：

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

#### bootweb 的运行槽

| 地址 | 用途 | 说明 |
|---|---|---|
| `0x04300000` | 运行槽 | `bootcmd` 里 `nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000` 读的就是这里；默认读 512 KiB，镜像更大时读长度随镜像按 128 KiB 上取整 |

镜像最小填充到 `0x80000`（512 KiB，4 个 128 KiB 整块；当前镜像正好占满这 4 块，没有富余），超出时按 128 KiB 向上增长，`bootcmd` 的读长度跟着镜像实际大小走；写入是**紧凑**的：镜像第 k 块落到从目标地址起的第 k 个好块，坏块跳过而不是拒写，与 `bootcmd` 的 `nand read`（`nand_read_skip_bad`）同一顺序；窗口内好块不够放下镜像时 fail-closed 拒写，并提示换一个更靠前的地址。

#### 两种 NAND 载体

SPI-NAND（`spi-nand0`，2 KiB 页 / 128 KiB 块 / 256 MiB / OOB 128 B）与并行 NAND（`nand0`，同页块粒度，OOB 64 B 或 128 B）都按同一套运行时发现放行：页/块 = 2 KiB/128 KiB、OOB 64/128 B、容量 256 MiB，并把命中的 `mtd geo=… name=…` 打到串口；形状不符时打 `mtd-shape …` 供现场判断。字段偏移与驱动无关，同一组 `0x70`/`0x98`/`0xa0` 对两家都成立；OOB 大小不参与写路径（ECC 由驱动放）。未接受 4 KiB 页/256 KiB 块与 128 MiB SKU（分区表是 DTB 的 `/part@128`）。并行 NAND 的写路径待真机复验 ECC 放置。

#### 实测：本机的坏块与 OOB 布局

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

#### UBI 写入器与内核兼容性（2026-12-05 真机取证结论）

ZWRT 布局的 UBI 写入器产出的形状与真内核（linux-7.3.7，无厂商 UBI 补丁）的 attach 规则逐条对齐：

- 卷表：两份 layout volume（各占拼接区头两个好块）、`image_seq` 全区一致、`rootfs`（static）+ `rootfs_data`（dynamic），reserved 数量按「实际可用好块 − 坏块预留」计算，保证内核 `init_volumes` 不会 `-ENOSPC`；
- **static 卷形状**：`used_ebs-1` 之前的每个 LEB 必须携带整块数据（`validate_vid_hdr` 的 `bad data_size` 检查），只有最后一个 LEB 允许不满。增量收缩刷写时，包的最后一块真数据 LEB 会**填充到整块**（0xFF 尾、data_crc 覆盖整块）——squashfs 按 `bytes_used` 读取，永远不碰填充区；
- 全 0 寿命耗尽块（OOB 无坏块标记但读出全 0）在扫描阶段退役，bootweb 与内核的坏块视图保持同步；
- 写完全部按内核视角回读自检：两份 layout + 卷表/VID 类型一致 + 逐 LEB 数据/CRC/used_ebs + 填充区确为 0xFF，最后才写 kernel1。

`GET /api/audit` 就是这套规则的运行时镜像：把当前 flash 的 UBI 按真内核的 `validate_vid_hdr`/`check_av`/`scan_peb` 逐条过一遍，`attach: ok` 才代表内核真的能挂上。

#### kernel0 引导替代方案（bootcmd 保持 `zxboot`）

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

刷入 DTB 后，`ubiconcat0` 的几何变了，需要按新分区表重新制作 UBI（这一步在 U-Boot / sysupgrade 侧完成，不是本页的功能），再把镜像写到 kernel0 头部：

```text
nand erase 0x200000 <0x200000 或 0x400000>
tftpboot 0x93000000 bootweb-sg350h-kernel0-<2m|4m>.img
nand write 0x93000000 0x200000 <0x200000 或 0x400000>
```

`bootcmd` 保持原厂 `zxboot`，`BootImageNum` 必须为 0。当前 bootweb 在无恢复请求时只是返回；若由 zxboot 直接拉起，返回后 bootcmd 已结束，会停在 U-Boot 提示符。因此这条路径要真正可用，还需要让 bootweb 在超时后自行引导 kernel1 的 ZWRT（或把 FIT 配置改成按顺序执行 bootweb → kernel1 的 script）；本仓库当前提供的是**打包与让位工具**，不含该启动链改造。

### 已知限制

1. **原厂 14 分区整片还原未实现**：`sg350h-stock` 表只接受「无根的 ZTE 单槽包」（内存系统，写 kernel0）；原厂固件本身由 14 个独立分区镜像组成，这套还原格式和写入器还没有。ZWRT 布局的整包写入已经实现。
2. **并口 NAND 写路径待真机复验**：读路径两家语义一致，但 `nand_base` 的 ECC 放置与 SPI-NAND 的片内 ECC 不同。
3. **未接受的形状**：4 KiB 页/256 KiB 块、128 MiB SKU。
4. 原厂 kernel0 的整机 FIT 内嵌 6 个 flat_dt，包级 DTB 提取只接受单个 flat_dt，这类 FIT 暂不能直接作包成员。
5. `tools/page.py` 的预算检查在服务端跑：预算一超表现是「页面 500」，改页面后先 `python tools/page.py > /dev/null` 过一遍。
6. `test_bootweb.HttpTests` 的两个 loopback 用例（`test_disconnect_after_confirmation_continues_once_and_status_stays_available`、`test_real_loopback_server_upload_fail_and_locked_confirm`）仍用已退役的 `d840n-ubi` 布局起 demo 服务，报 `layout has no configured base fingerprint`（布局表已移除），与 SG350H 无关。`tools/verify.py` 会把 `offline_pass` 记为 `false`。SG350H 专属套件（`test_bootweb.py -k SG350H`，29 项）与原生服务套件（`test_native_service.py`，56 项）均全绿；本机资源紧张时全量跑偶发 `MemoryError`，单跑或重跑即过。
7. **关机后立刻上电，厂商 U-Boot 自己的网络不可用**：GPY211C 在电源没放干净时不会真正复位，`ping`/`tftpboot` 会卡在 `Loading:`。这是板级上电时序，不是 bootweb 能修的（bootweb 里那段 PHY 修复只作用于 bootweb 建网络之前）；刷机前断电等 5 秒以上即可。

## 源码与文档

- `src/`：校验、任务、HTTP、擦写及按键入口逻辑。
- `include/`：平台与 NAND/原始以太网接口。
- `adapter/`：开发入口、链接脚本、lwIP 桥和 SG350H 运行时发现适配。
- `web/`：`index.html`（结构）、`app.css`、`core.js`（切片/格式判别的纯函数）、`app.js`（DOM 与上传）。设备没有文件系统、CSP 只允许内联，所以 `tools/page.py` 构建时把四者折成一个文档嵌入固件；`core.js` 同时被 `tests/page_slice.js` 直接在 node 里对真实分区表跑切片算术。
- `tools/`：构建、校验、镜像打包、页面折叠与本机预览。
- `tests/`：合成更新包、内存 NAND、原生 HTTP 与真实 lwIP 的内存测试。
- `docs/INSTALL-SG350H.md`：安装背后的分区、坏块、写入策略与回退分析（命令速查见本文「怎么刷」）。
- `docs/bootweb-layout-sg350h.svg`：分区与 bootweb 占位图。
- `docs/SAFETY-AND-FORMATS.md`：固定布局、格式与写入保护。
- `docs/HARDWARE-TESTS-AND-ROLLBACK.md`：实机门槛、备份及串口回退约束。
- `WORKLOG-2026-12-03.md`：当天完整工作记录（事实、能力、页面、验证、遗留）。

bootweb 自有代码按 GPL-2.0-only 提供；lwIP 继续遵循其 BSD-3-Clause 许可，见 `LICENSES/lwip.txt`。厂商 dump、IDA 数据库、构建产物、设备配置及原厂参数不纳入源码交付。
