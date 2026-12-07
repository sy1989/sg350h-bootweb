# SG350H bootweb 安装与使用（TTL 串口 + TFTP）

bootweb 的 SG350H 镜像落在 **others 分区空闲尾部 0x4300000..0x4700000（4 MiB）**，
原厂只在 others 开头写 120 字节 tag、在 0x580000 写 ZXICVID 块，这段窗口两套布局
（原厂 14 分区 / ZWRT 7 分区）都不使用，写入它不会影响系统启动。

分区排布、bootweb 两个槽的位置见 `docs/bootweb-layout-sg350h.svg`
（README 的「SG350H 分区与 bootweb 占位」一节）。

> 要照着敲命令装机的，先看 README 最上面的「安装指南」：那里只有两条最短路径
> （boot 模式 / 分区可写时 telnet），本文是它们背后的分区、坏块与回退分析。

## 构建镜像

```
# Windows（zig 已解到 .build/toolchain/）
python tools/build.py --zig .build/toolchain/zig-x86_64-windows-0.14.1/zig.exe \
    --sg350h
python tools/mk_sg350h_img.py            # -> out/bootweb-sg350h.img

# WSL / Linux（同一份产物，sha256 必须一致）
python3 tools/build.py --sg350h --zig ~/zig0141/zig
python3 tools/mk_sg350h_img.py
```

只有这一种构建和一个镜像：擦写回调始终编译进去，能不能写由保护区、写窗口和运行时指纹
门禁决定，不由编译开关决定。产物是 `.build/bootweb-sg350h.bin`，没有只读版。

zig 0.14.1 从 PyPI 的 `ziglang` 包取（wheel 内就是官方编译器）：`ziglang-0.14.1-py3-none-win_amd64.whl`
解压后是 `zig.exe` + `lib/`，`lib/` 必须放在 `zig.exe` 同级目录，否则报
`unable to find zig installation directory`。lwIP 2.2.0 需在 `.build/deps/lwip-2.2.0/`，
`tools/verify.py` 会用 `dependencies.lock.json` 里的 `source_and_headers_sha256`
（181 个文件）核对是不是同一份源码。

- 链接/加载地址 0x93000000，legacy uImage，type standalone。
- 运行时发现 attach：mtd_info / eth0 / RX hook 全部运行时发现（与 F7005 同一路线），
  BTL 块 0x0..0x20000 的 SHA256 必须等于实测指纹
  `2ddcc300c1116a019e66a3cff88c836002dd6c26ed37f11cd2b26607c3656b39`，不匹配则拒绝启动服务。
- 运行时自动识别当前布局：读 0x200000 首页，`UBI#` → ZWRT（layout 2），否则原厂（layout 3）。
  页面左栏可手动切换原厂 14 分区表与 ZWRT 7 分区表（`GET /api/layouts` 返回两张表，
  左栏列表按 `mtd1（boot）` 排（mtd 编号成列、名称在括号里，点击跳到该卡片），
  卡片按所选表列出每个分区的信息、镜像、模式与刷写按钮）；受保护的 boot/others/tags/vid
  默认灰显，点卡片确认危险提示后才解锁。跨表恢复的 URL 带表名：
  `/api/upload/restore/<stock|zwrt>/<分区>/<模式>[/<偏移>]`。
- **所有写入 fail-closed**：没有打开的档位、区间或未通过门禁时一律拒绝，erase/write
  返回 -1。保护区策略见下。

## 两种 NAND 载体（SPI-NAND / 并行 NAND）

同一套固件在这个板族上出现过两种存储载体，bootweb 的同一份镜像要能都认：

| 载体 | mtd 名 | 驱动 | 典型几何 | OOB |
|---|---|---|---|---|
| SPI-NAND | `spi-nand0` | `spinand` | 2 KiB 页 / 128 KiB 块 / 256 MiB | 128 B（含片内 ECC） |
| 并行 NAND | `nand0` | `nand_base` | 2 KiB 页 / 128 KiB 块 / 256 MiB | 64 B（部分 2 Gbit 料号 128 B） |

运行时发现据此放行两种组合：

- **页/块大小 2 KiB/128 KiB 是硬条件**。镜像格式（uImage 数据长度、UBI PEB=128 KiB、
  分区表偏移）都建立在这个粒度上，换了就不是"同一份镜像"了。
- **写路径与 OOB 大小无关**：走 `mtd->_write_oob` 的 `MTD_OPS_PLACE_OOB`，只给数据页、
  由驱动自己放 ECC，所以 64 B 和 128 B 的料号都能用同一份代码。**但 OOB 备份的格式
  与芯片绑定**：`/api/state.oob_bytes` 上报实时 `mtd_info.oobsize`，页面按它识别
  整片/单分区 OOB 的 stride，校验层也只接受与之相符的备份——把 64 B spare 的 dump
  恢复进 128 B 的芯片会整体错页，直接拒绝而不是猜。
- `struct mtd_info` 的字段偏移是 U-Boot 编译出来的**结构布局**，与驱动无关（`spinand`
  和 `nand_base` 填的是同一张表），所以实测的 0x70 `_erase` / 0x98 `_read_oob` /
  0xa0 `_write_oob` 对两种载体同样有效。
- 串口会打印实际命中值，先看这一行再判断有没有必要重编：

```
[bootweb] mtd geo=0x10000000/0x20000/0x800/0x80 name=spi-nand0
```

发现不了但形状接近时（例如 4 KiB 页 / 256 KiB 块、128 MiB SKU），会打印
`[bootweb] mtd-shape size=0x… erase=0x… page=0x… oob=0x…` 而不是静默失败，
照这行就能判断要不要新增 profile。**未接受**的两类：4 KiB 页/256 KiB 块（页粒度
与镜像格式不符）、128 MiB SKU（分区表是 DTB 里的 `/part@128` 兄弟节点，与 256 MiB
表不同，不能拿 256 MiB 表去写）。

并行 NAND 上**写路径仍需真机复验**：读路径（`_read_oob` + `MTD_OPS_PLACE_OOB`）两家
语义一致，但 `nand_base` 的 ECC 放置与 `spinand` 的片内 ECC 不同，第一次写必须先用
`--f7005-write-test` 之外的单块试验确认回读 CRC。

## 写入策略（默认构建）

| 区域 | 范围 | 默认 | 说明 |
|---|---|---|---|
| BTL + U-Boot 代码 | 0x0..0x180000 | **锁定** | 刷坏它就失去唯一的写入器 |
| env（含 bootcmd） | 0x180000..0x200000 | 可写* | 改 bootcmd 是写 boot 分区的主要目的 |
| bootweb 自身窗口 | 0x4300000..0x4700000 | 可写* | 服务从 RAM 运行；覆盖后重启就回不到本页，需重刷 |
| 其余分区 | — | 可写* | kernel0/kernel1/osgi/usercfg/… |

\* 「可写」指校验层不阻止。默认构建就是设备构建，通过发现式擦写路径实现这些分区的裸分区恢复、bootcmd 编辑、清空 overlay 与整包系统写入（`系统刷写` 页）；`--unadapted` 的验证构建只做校验与读。

页面恢复时这些范围是**按分区**发布给浏览器的（`/api/state` 的 `partitions[].writable` 与
`protected`）：单个分区仍用 `/api/upload/restore/<分区名>/...`；整片写则用新增的绝对地址路由
`/api/upload/whole/<十六进制地址>/<padbad|oob>[_pad]`，设备按 flash 地址写 `[addr, addr+len)`，
可以跨分区边界。整片页把 0x200000..0x10000000 的连续可写区按设备上报的 `upload_capacity`
（当前 144 MiB）切成片，切片按**上传字节数**计（含 spare），所以带 128 字节 spare 的整片 dump
恰好 2 片，不带 spare 也是 2 片（旧协议每个分区至少一片，原厂表至少要 14 片）。
设备端 `bw_span_writable()` 逐块核对，永不触碰 0x0..0x180000 保护区；整片页在 ZWRT 表下隐藏。
`others` 整段 6 MiB 都可写，包括 0x4300000 处的 bootweb（页面在选文件时会检查这 4 MiB：没有内容就提示会刷掉 bootweb、
提示到「bootweb 与 env」页重刷，并可选同时恢复 bootcmd）。只有含 BTL/U-Boot 代码区的请求在擦除前被拒绝，
不会写一半再失败。

镜像覆盖到受保护区时（例如 `code` 档恢复 2 MiB 的 `boot` 整分区备份），页面先列出要跳过的区间
（`0x0-0x20000`）并说明「不擦不写、保持设备原样」，确认后才从保护区之后切请求：BTL 留设备的，
U-Boot 主体与 env 取镜像里的。设备端对任何包含保护块的请求整段拒绝，且是在第一次擦除之前。

每张分区卡片带 mtd 编号：灰显分区的「解锁」只解除界面门闩（点击卡片本身，不再有全局「一键解锁」），
解锁后仍是逐张刷写、一张卡片一次，没有勾选也没有批量恢复——批量只有「整片写」一页（按原厂表升序、失败即停）。
解锁只放行该档实际开放的块：默认档的 boot 分区仍只有 env 可写，`code` 档多出 `0x20000..0x180000`，`all` 档整段可写。
进度就写在这张卡片刷写按钮下面一行，页面没有全局状态条。

「整片写」是左栏独立的一页，只在原厂表下出现。整片 dump 不再按分区逐张发布：页面用
`BWCore.wholeRawPlan()` 算出连续地址片，每片一次 `/api/upload/whole/0x.../padbad|oob` 请求
（可跨分区边界，144 MiB 缓冲下整片恰好 2 片），任一片失败即停。分区卡片仍按原厂表列出、
名称后标 mtd 编号（`whole（mtd0）` 整片视图 … `GN25L95_datas（mtd14）`），编号取自
`src/fdt.c:366` 的校验表；卡片进度条显示当前写入的绝对地址落在哪张卡，顶部进度条是整片总量。
env 是 boot 尾部子区、不单独占 mtd，也不随整片写：整块读写在「bootweb 与 env」页的「高级模式」里。
选中 ZWRT 表时这一页不出现（它固定按原厂表切片），左栏剩「分区刷写」「内存引导」「系统刷写」「bootweb 与 env」与「自检」。默认跳过整个 boot 分区（0x0..0x200000，含 BTL、U-Boot 代码与 env）；
「同时写入 boot 分区」勾选框仅在固件报 `can_uboot_write=true` 时可用，否则灰色禁用。勾选后的起点按档位取：
`code` 档从 0x20000 开始（BTL 那 128 KiB 不写），`all` 档从 0x0 开始。

需要写 `0x0..0x180000` 的人自行编译，三档只能选一档，默认（不加参数）是锁死档，也是唯一随仓库发布的：

| 档 | 参数 | `BW_UBOOT_WRITE_MODE` | 仍然锁死 |
| --- | --- | --- | --- |
| 锁定（默认） | 不加 | 0 | `0x0..0x180000` |
| U-Boot 代码区 | `--allow-uboot-write code` | 1 | `0x0..0x20000`（BTL） |
| 整段全开 | `--allow-uboot-write all` | 2 | 无 |

```
python tools/build.py --zig <zig> --sg350h --allow-uboot-write code
python tools/build.py --zig <zig> --sg350h --allow-uboot-write all
```

两档都是在默认设备构建上加解锁参数。产物是
`bootweb-sg350h-ubootcode.bin` / `bootweb-sg350h-ubootwrite.bin`，还要自己包成 uImage：

```
python tools/mk_sg350h_img.py --bin .build/bootweb-sg350h-ubootcode.bin \
    --out out/bootweb-sg350h-ubootcode.img
```
指纹门禁只校验 `0x0..0x20000`：`code` 档改的是这个窗口之外的 U-Boot 主体，写完仍能进页面；
`all` 档动到 BTL 后本镜像会被门禁拒绝，系统还能起但页面回不来，只能靠 TTL 重刷 `0x0..0x20000`。

## 首次刷入（原厂 U-Boot 控制台）

前置：TTL 115200 8N1；电脑 TFTP 服务器（如 tftpd64），放 `bootweb-sg350h.img`；
网线接光猫 LAN 口，U-Boot env 已有 `ipaddr`/`serverip`（默认 192.168.1.x 段，
用 `printenv` 核对，必要时 `setenv ipaddr ...; setenv serverip ...`）。

```
# 1. 上传到 RAM
tftpboot 0x93000000 bootweb-sg350h.img

# 2. 擦除 others 空闲尾部（不要动 0x4200000..0x4300000 的 tag 与 0x4780000 的 VID 块）
nand erase 0x4300000 0x400000

# 3. 写入（长度用镜像实际值，最小 0x80000，按 128 KiB 增长；mk_sg350h_img.py 会打印）
nand write 0x93000000 0x4300000 0x80000

# 4. 试运行（不改动 bootcmd）
nand read 0x93000000 0x4300000 0x80000
bootm 0x93000000 serve
```

`serve` 参数强制常驻服务模式（SG350H 构建仍不采样 Reset 键，服务入口只有这一条）。
键本身的映射已经和 ZWRT 源码核过、是对的：`zx279133-star-sg350h.dts` 的 `button-reset`
是 `gpio0` line0、`GPIO_ACTIVE_LOW`；`zx279133.dtsi` 的 `gpio-ranges` 把 line0 映到
pinctrl **pin14**；注入的 pinctrl 驱动里 bank0 第三段（count 3 width 2）让 pin14 落在
`0x10e20000` 的 bits[30:29]，且 `gpio_mux_ranges` 的 `{14,1,1}` 表示 pin14 的 GPIO 值是
**01**；GPIO 驱动的 DATA 在 `+0x14`、位号等于 line 号，所以是 `0x10d10014` bit0。
没打开的只是**上机实测**这一环，而它现在可以在页面上补：自检页的「读取 Reset 键」
（`GET /api/key`）只读 mux/DIR/DATA 三个位置、不写任何寄存器，松开读一次、按住读一次，
两次结论不同就说明引脚与极性都对；mux 不是 01 或 DIR 是输出时直接报「读数无效」而不去修。
它**不进**自动自检——读的是 U-Boot 未必映射的寄存器，踩空会当场异常，第一次请接着串口点。
服务起来后串口会打印 `attach-readonly-net-ready`、MAC 与 token。

#### 在 ZWRT 里核对同一颗键（先做这一步）

页面上读的是 U-Boot 环境下的寄存器，和 ZWRT 内核看到的是不是同一个引脚，要在 ZWRT 里交叉验证一次。
**先停掉按键动作**，否则短按就会重启、按住 5 秒会 factoryreset：

```
cat /etc/rc.button/reset      # 短按(SEEN<1) → REBOOT；按住≥5s → failsafe；≥5s 后松开 → FACTORY RESET
mv /etc/rc.button/reset /etc/rc.button/reset.off    # procd 每次事件都重读脚本，不用重启
```

然后四项一起看：

```
grep -B2 -A6 -i "reset" /proc/bus/input/devices     # 找到 gpio-keys 的 eventN
evtest /dev/input/eventN                            # 按下: type 1 (EV_KEY), code 408 (KEY_RESTART), value 1
devmem 0x10e20000                                   # bits[30:29]=01 → (值 & 0x60000000) == 0x20000000
devmem 0x10d10000                                   # bit0=0 → 输入方向
devmem 0x10d10014                                   # bit0: 松开 1 / 按下 0（低有效）
mount -t debugfs none /sys/kernel/debug 2>/dev/null; grep -E "pin 14" /sys/kernel/debug/pinctrl/*/pinmux-pins
                                                    # 应显示 pin 14 (gpio0)，说明没被别的外设占走
mv /etc/rc.button/reset.off /etc/rc.button/reset    # 用完恢复
```

四项都对上，再回 U-Boot 点页面那个按钮：松开 `raw=1`、按下 `raw=0`，两边一致才算这张表可信。
反过来，若 ZWRT 里对而 U-Boot 里 `mux≠1`（页面报「读数无效」），说明 vendor U-Boot 把 pin14 复用成了
别的东西——这才是会卡住的真实原因，不是编号写错。

**恢复地址 192.168.1.2**（与厂商 U-Boot 自己的 `ipaddr` 分属不同地址，互不冲突），
电脑设静态 `192.168.1.3/24`，无需网关。地址/端口/窗口均可编译期改：

```
python tools/build.py --sg350h --ip 192.168.1.2 --port 80 --window-ms 10000
```

同一次构建里 lwIP netif、监听端口和页面读的是同一组宏（`BW_IPV4`/`BW_PORT`/
`BW_BOOT_WINDOW_MS`），不会出现“网卡一个地址、服务另一个地址”。**只有这一个时间参数**：
`--window-ms 0` 关闭自动窗口（只认 `serve`）。按住 Reset 的 3 秒是固定常量
`BW_RESET_HOLD_MS`，不是第二个窗口，也没有对应命令行开关。

### 启动窗口：`/recover` 与 Reset 并行

无参数 `bootm 0x93000000`（即 bootcmd 里的写法）开**一个** 10 秒窗口：

1. 先把链路和 HTTP 监听拉起来，再开 `BW_BOOT_WINDOW_MS`（默认 10000 ms）的窗口；
2. 窗口内**只有** `GET /recover` 会激活服务：浏览器随后被 302 重定向到 `/`，页面正常；
3. 窗口内任意时刻**按住 Reset 满 3 秒**也能激活：按键在网络轮询钩子里采样，和 HTTP 并行，第 6 秒按下、第 9 秒按满即算。窗口到期时只要 Reset 还**按着**，就继续等它按满 3 秒，不会因为时间到把这次按键丢掉——第 8 秒按下、第 11 秒按满也算；中途松手则放弃、窗口照常结束。激活后直接访问 `/` 就是页面，不需要 `/recover`；
4. 其它任何请求（包括 `/`、`/api/state`）一律 403 并提示去 `/recover`，**不会**激活、也不会延长窗口——局域网里别的设备扫端口、路由器的 HTTP 探测都误触发不了；
5. 窗口内 ICMP 正常回显：`ping 192.168.1.2` 通，可先确认设备在线再决定是否进恢复；
6. **激活后常驻到重启**，不再有空闲超时——刷机、导出 env 这类操作不能被计时器掐断；
7. 窗口到点两个触发都没发生 → bootweb 返回，bootcmd 继续执行 `zxboot`，原厂系统照常启动。

进门来源同时写进串口日志和 `GET /api/log`：`[bootweb] entry: reset-key (Reset hold 3000 ms, window 10000 ms)`
或 `[bootweb] entry: /recover (HTTP)`；`/api/state` 的 `entry` 字段与页面「设备信息」的
「进入方式」也显示同一结论，不接 TTL 也能判断是按键进的还是网页进的。

页面底部「启动已安装系统」按钮（`POST /api/boot`）用于反方向操作：不重启、不写 flash，
直接交出控制权让 bootcmd 继续启动系统。

## 改 bootcmd（可选，刷入验证成功后再做）

改 env 里的 bootcmd 让每次开机自动进入 bootweb（F7005 同款链式写法）：

```
setenv bootcmd 'nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot'
saveenv
```

- 镜像最小填充到 0x80000（512 KiB = 4 个整块），代码+页面超出时按 128 KiB 向上增长：文件长度、uImage 的 size 字段、`nand write` 长度和 bootcmd 的读长度始终是同一个值，不会出现「写 1.5 块、后一块是旧内容」；当前代码+页面约 294 KiB，仍在 512 KiB 内，所以 `0x80000` 现在还够用。镜像涨过 512 KiB 后，把 `nand read` 的长度一起改成实际值（页面补链会自动按选中镜像大小算）；
  `nand_read_skip_bad` 是“凑够长度为止”，多读的部分 bootm 不解析。
- `; zxboot` 兜底：10 秒窗口内没人访问 `/recover`、也没按住 Reset 3 秒即返回，原厂系统照常启动。
- 只想手动进入时不要改 bootcmd，保留 `bootweb` 变量即可：
  `setenv bootweb 'nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000 serve'`，`saveenv`。
- 想彻底关掉自动窗口（只认 `serve`）：`--window-ms 0` 重新编译。
- env 为单副本 512 KiB（0x180000 起，CRC 覆盖整块）；写坏只会打印
  `*** Warning - bad CRC, using default environment` 后继续启动，不会变砖。

也可以直接在页面上改（写版固件）：左栏「bootweb 与 env」页的 bootcmd 段，文本框里就是当前值，下面显示这一块的
CRC 结论；改完点「写入 bootcmd」。同一页「高级模式」里的 bootenv 段可整块读写 512 KiB env 镜像（写入后回读校验）。设备只替换 `bootcmd` 一个变量，`ethaddr`、`mtdparts` 等厂商变量逐字节
保留，整块 CRC 重算后回读校验。**CRC 本来就不对的块会拒绝写入**——先整块恢复 `env`，不要在坏块上叠写。
串口 `setenv` 仍然是最后的兜底。

这一步**不要靠记忆**：装好 bootweb（首次刷入或页面上自升级）后，设备会在开机、写入 bootcmd 后、升级完成后
各读一次 bootcmd，判断里面是否同时含 `0x4300000` 与 `0x93000000`。缺命令时页面在分区卡片上方直接出黄色
横幅和「补上启动命令」按钮，点一下会读回设备上的当前值、拼成 `nand read 0x93000000 0x4300000 0x80000;
bootm 0x93000000; <原命令>`，确认后写入（读长度是旧的 0x40000 也算「缺命令」，会一起改成 0x80000）——否则下次开机跑的是原厂 `zxboot`，页面再也回不来。

## 在 ZWRT 系统里写（SSH）——写不了，要回 U-Boot

**ZWRT 起来以后，从 Linux 侧写不进 `others`，也改不了 bootcmd。** 这不是权限问题，是设备树把这几块注册成只读分区了。

> **2026-12-04 实测补充：没有例外，kexec 也走不通。** 设备上直接调 syscall 的结果是
> `kexec_load -> ENOSYS`（`CONFIG_KEXEC` 没编）、`kexec_file_load -> EBADF`（编了，但
> `drivers/of/kexec.c` 用 `of_kexec_alloc_and_setup_fdt()` 从 live 设备树克隆 DTB，
> 没有注入点，`read-only` 会原样带进新内核）。加上 `/dev/mtdblockN` 被 `set_disk_ro()`
> 挡住（`pwrite: Operation not permitted`），Linux 侧三条路全断。
> **可写分区只能靠重刷带 DTB 补丁的固件**（`sy1989/ZWRT` 的 `feat/sg350h-unlocked-build`，
> DTS 里 `read-only` 8→4，`sysupgrade -n` 即可）。下面的只读分析和 U-Boot 路线仍然成立，留作兜底。
>
> 2026-12-05 又补了一轮：`kexec_file_load` 加载能成功，`-e` 却一定卡住 ——
> `machine_shutdown()` 里的 PSCI `CPU_OFF` 在这块板的 BL31 上不返回（CPU 热插拔同样死机），
> 与内核配置无关。原先那套 kexec 安装工具已删除，只留无副作用的 syscall 探针 `kprobe.c`；
> 结论与复核方法见 `tools/sg350h-kexec/README.md`。

`zx279133-star-sg350h.dts` 的分区表里，`boot`、`others`、`parameter tags`、`GN25L95_datas` 四个节点都带
`read-only;`（并行 NAND 与 SPI-NAND 两份表各写了一遍）。`ofpart` 解析器把它翻成 `mask_flags = MTD_WRITEABLE`，
`add_mtd_partitions()` 再把这一位从分区 flags 里清掉，于是：

```
cat /sys/class/mtd/mtd3/flags     # 没有 0x400（MTD_WRITEABLE）这一位
cat /proc/mtd                    # 分区编号以这里为准；others 通常是 mtd3
mtd -p 0x100000 write /tmp/bootweb-sg350h.img mtd3
# Could not open mtd device: mtd3 / Can't open device for writing!
```

`/dev/mtdN` 的 open 在 `mtdchar_open()` 里就检查这一位，带 `O_RDWR` 直接失败，所以 `flash_erase`、`nandwrite`、
`nanddump -w` 全部在第一步退出。`chmod`、root、`flash_unlock` 都解不开：`flash_unlock` 解的是 `MTD_POWERUP_LOCK`，
和 `read-only` 是两个东西。

也没有“整片设备”可以按绝对偏移绕：`spi-nand` 的 flash 节点带 `partitions-only;`，驱动走的是
`mtd_device_parse_register_partitions_only()`，**master 不注册**，`/dev/mtd0` 就是 `boot` 分区本身。

同理 env 所在的 `boot` 分区（0x180000..0x200000）也是只读，`fw_setenv` 在这台机器上一样写不了。这是原厂有意的：
系统起来之后碰不到引导区。

### 能写的只有两处

| 路径 | 为什么能写 |
|---|---|
| U-Boot 提示符（TTL） | `nand erase` / `nand write` 直接给 SPI-NAND 控制器下命令，不看 Linux 分区表 |
| bootweb 页面（写版固件） | 固件在 RAM 里跑，调 U-Boot 的 `nand.read/write` 回调，同样不经内核 |

所以第二次刷入和第一次一样：接 TTL，`tftpboot` + `nand erase` + `nand write`。已经装过 bootweb 的机器更省事：
`bootm 0x93000000 serve` 进页面点「bootweb 自升级」，它按好块顺序写 0x4300000 并回读 SHA256。

```
tftpboot 0x93000000 bootweb-sg350h.img
nand erase 0x4300000 0x400000
nand write 0x93000000 0x4300000 0x80000
nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000 serve
```

进页面后在「bootweb 与 env」页改 bootcmd 即可（页面自己写 env、重算 CRC、回读校验，不经内核），
不必在 U-Boot 提示符里敲 `setenv`。这样整台机器只需接一次 TTL。

### 想确认 bootcmd 当前值（只读）

Linux 侧本来就没有 `printenv`：busybox 那个打的是 shell 环境变量，跟 U-Boot 的 bootcmd 没关系；
`fw_printenv` 要装 `uboot-envtools`，而 ZWRT 没有为 zte 板生成 `/etc/fw_env.config`，得自己写：

```
opkg install uboot-envtools
cat > /etc/fw_env.config <<'EOF'
# device     offset      env_size   erase_size
/dev/mtd0    0x180000    0x80000    0x20000
EOF
fw_printenv bootcmd
```

**读可以，写不行**：`fw_setenv` 以 `O_RDWR` 打开 `/dev/mtd0`，撞上只读标志就退出来（`-EPERM`）。

不装包也能看，直接读 flash 里 env 开头 2 KiB：

```
dd if=/dev/mtd0 bs=1024 skip=1536 count=2 2>/dev/null | tr '\0' '\n' | head -40
```

`0x180000/1024 = 1536`（不是 384，384 KiB 只是 0x60000，落在 u-boot.bin 中间），`mtd0` 是 `boot` 分区
（编号以 `/proc/mtd` 为准）。env 单副本 512 KiB，开头 4 字节 CRC，后面就是 `key=value` 用 NUL 隔开的序列，
`tr '\0' '\n'` 就能逐行看；bootcmd 通常在最前面几只。

先看头部 16 字节对位，比读整段可靠：`baudrate` 是第一条变量，所以 `0x180000` 必然是

```
cb 32 12 8f 62 61 75 64 72 61 74 65 3d 31 31 35     .2..baudrate=115
```

即 4 字节小端 CRC（本机 `0x8f1232cb`，校验范围 `0x180004..0x200000`，含尾部 0x00 填充）+ `baudrate=115200`。
不是这个形状就说明读错了位置：`mtd -p` 走的是带 OOB 的原始读，文字会被 64 字节 spare 区插花，看着像指令乱码。

### 别把 u-boot.bin 里的字符串当成第二份 env

按 128 KiB 块扫 `bootcmd|ethaddr|mtdparts|baudrate` 会命中三块，只有最后一块是真的：

| 块 | 实际偏移 | 内容 |
| --- | --- | --- |
| 0x80000 | 0x8D3C8 | u-boot.bin 里编译进去的**默认 env**（`bootcmd=zxboot`、`baudrate`、`ipaddr`、`serverip`，无 `ethaddr`） |
| 0xA0000 | 0x95300 | u-boot 命令帮助字符串（`bootcmd` 命令名、`No CLI available`） |
| 0x180000 | 0x18009A | 真正的 env 里的 `bootcmd=zxboot` |

区分方法：u-boot.bin 只占 `0x20000..0x0E0000`（上面全是 0xFF），所以 0x80000/0xA0000 在代码段中间；
真 env 在 `0x180000`。另外 env CRC 只对 `0x180000` 这一块按 512 KiB 算法算得上，对 0x10000/0x20000 等
长度都对不上——`bw_env_set()` 用的就是这个长度，不用改。

顺带一个兜底：那份内置默认 env 的 `bootcmd` 也是 `zxboot`，所以就算把 env 写成坏 CRC，U-Boot 仍会退回
默认 env 启动原厂系统（代价是默认 env 没有 `ethaddr`，网口 MAC 会变成随机值）。

### 一个不要用的口子

`/dev/mtdblockN` 的写路径**不检查** `MTD_WRITEABLE`（只有 `mtdchar` 查），所以内核编了 `CONFIG_MTD_BLOCK` 时
`dd of=/dev/mtdblock3` 理论上能写进去。别这么干：mtdblock 有写回缓存、按整块对齐擦写，会绕开 OOB 与坏块处理，
一旦把 `others` 开头的 BootImageNum tag（+0）或 ZXICVID（+0x580000）写坏，`zxboot` 认不出分区表，比 bootweb 坏了
严重得多。真要在 Linux 侧改这块，只能改 DTS 去掉 `read-only` 重编内核——为一个 512 KiB 的窗口动引导区保护，不值得。

### 附：如果哪天分区变成可写

`mtd -p` 的坏块检查有缺陷（`package/system/mtd/src/mtd.c`）：擦除用 `e + part_offset`（对），但
`mtd_block_is_bad(fd, e)` 用的是**分区内相对偏移**、从 0 开始，`-p 0x100000` 时查的是分区头部几块而不是目标区。
要跳坏块得用 `nand-utils`（包名不是 `mtd-utils`，2.3.0 只导出 `nand-utils` 与 `ubi-utils`）：
`flash_erase /dev/mtdN 0x100000 4`（第三个参数是字节偏移，不是块号）+ `nandwrite -p -N -s 0x100000`，
它的坏块判断用 `-s` 起点，是对的；校验用 `nanddump`，**不要加 `-o`**——`-o` 会把 64 B OOB 一起输出，
和文件比 sha256 永远不相等。

## parameter tags（mtd4）里是什么——实测 4 MiB dump

`parameter tags` 是 4 MiB @ `0x4800000`（`0x4800000–0x4C0000`），紧接 `others` 之后、`ubiconcat1` 之前，
两套 DTS 都标 `read-only`。它属于原厂固件的参数区，ZWRT 起来后**没有任何代码读它**（rootfs 在 UBI 里），
`sysupgrade` 也只重写 `kernel1` + `ubi0` 里的卷，所以刷 ZWRT 之后它就静静躺在那儿。

对这个 4 MiB 的实际 dump（`mtd2_parameter_tags.bin`，sha256 `a3757c63…`）逐字节看：

- **只有最后一个擦除块有数据**：分区内偏移 `0x3C0000–0x3DA000`，106,496 B；其余 3.87 MiB 全是 `0xFF`。
- 记录格式照 JFFS2 抄的：`85 19`（magic `0x1985`）+ 类型 + 长度 + 4 字节字段，12 字节头、4 字节对齐；
  `0xE001` 是目录项（带文件名）、`0xE002` 是文件内容（`ino/version/mode/atime/…` 都和 JFFS2 inode 对得上）、
  `0x2004` 是填充节点（46 条，全零）。但头部那个 4 字节不是 JFFS2 的 `hdr_crc`（同一个常量 `0x98f7fb1d`
  在几十条记录里反复出现），内容摘要也不是 `crc32(data)`，所以**它不是能 `mount -t jffs2` 的镜像**，别试。
- 共 7 个条目：

| 文件名 | 大小 | 内容 |
| --- | --- | --- |
| `flag_type` | 15 B | 多个版本，历史值为 `current : 0` |
| `GN28L95_datas_backup` | 0 | 只有目录项 |
| `BOB_CHIP_SELECT` | 12 B | `current : 2` |
| `UX3361_MCU_MODE` | 20 B | `UX3361_MCU_MODE : 1` |
| `GN28L95_CP_FLAG` | 12 B | `current : 1` |
| `UX3361.ini` | 25,199 B | 1031 行 ini：`[A2]` + `Table80h..Table86h`，逐字节一张表（`A2__00__0 = "50"` …），光模块校准/参数 |
| `paramtag` | 468 B | TLV：`TAGH0201` 头 + `STAR002396`（SN）+ `SG350H`（型号）+ `HV1.0.350H`（硬件版本）+ 4 个 MAC `30:23:CD:AE:C9:E1..E4` |

**这 468 字节的 `paramtag` 是全机唯一数据**（SN、型号、硬件版本、四个 MAC），`UX3361.ini` 是这块板的
光模块校准表。所以：整片备份必须把它收进来；恢复别人的备份等于把自己的 SN/MAC/校准换成别人的；
bootweb 与固件包都不写它。

### 为什么 bootweb 不放这里

`others+0x100000` 那 512 KiB 实测全 `0xFF`，`parameter tags` 前面 3.75 MiB 也全空，两个位置都放得下，
选 `others` 是因为风险不对称：

- **解锁面**：`tools/unlock` 的补丁只放开 `boot` 与 `others`，`parameter tags`、`GN25L95_datas` 保持
  `read-only`（`read-only` 从 8 处降到 4 处，`prepare.sh` 会断言这个数字）。把 bootweb 放这里就必须
  把这个分区也解锁，等于为了一个随时能从 `out/` 重刷的 512 KiB 固件，把不可再生的 SN/MAC/校准
  暴露成可写。
- **隔离**：bootweb 在 `others+0x100000..+0x180000`，离 `+0x0` 的参数头 1 MiB、离 `+0x580000` 的
  ZXICVID 4 MiB。擦除按 128 KiB 块走，只要 offset 算对就碰不到这两处。
- **失败代价**：bootweb 写坏只是落回 `zxboot` 兜底（bootcmd 链尾固定有它），重刷镜像即可；这块写坏
  没有任何原始数据能重建，只能靠整片 dump 回写。
- **工具生态**：原厂参数库借的是 JFFS2 的记录格式，将来若有人按 JFFS2 语义做 GC/整理，会把不相干的
  数据当垃圾收走；`others` 没有这个隐患。

真要多一层保险，做第二份 bootweb（`others+0x200000`，同样实测空白）比借这个分区可靠。


## 回退

- others 分区没有任何校验，重新 `nand erase 0x4300000 0x400000` 即可移除 bootweb。
- bootcmd 改坏进不了系统：TTL 打断后 `setenv bootcmd zxboot; saveenv` 即还原。
- ZWRT 系统起不来：在「系统刷写」页重刷正式包，旧 overlay 一定被清掉、得到一个干净系统
  （要留配置得在原系统里用 `sysupgrade`）。卷表健康时只擦用过的块，几秒完成。
  只想清 overlay、不换固件：用「系统刷写」页的「清空配置」卡（它保留卷表和 rootfs）。
- 本安装流程完全不触碰 boot/kernel/others 头部/parameter tags/GN25L95 之外的分区。

## 装系统：`系统刷写` 页的三张卡

左栏「系统刷写」给两张装系统的卡（区别是擦不擦 UBI），
再给一个不换固件的操作：「清空配置」只清 overlay，保留卷表与 rootfs。

| 卡 | 收什么包 | 写什么 | UBI |
|---|---|---|---|
| 刷临时内存系统 | 带 480 B ZTE 头的 FIT，**没有** squashfs 根（`sg350h-initramfs-zteheader.bin`，约 19.7 MiB）；也收裸 `.itb`（写入前自动补 480 B 槽头） | 只写启动槽：原厂表 `kernel0`、ZWRT 表 `kernel1` | 一个字节都不动 |
| 刷正式系统 | 有 UBI：`immortalwrt-…-squashfs-sysupgrade.bin`（tar：kernel + root）或带根单槽包；无 UBI：`rootsz=0` 的单槽 initramfs/过渡固件 | 有 UBI：按官方顺序先写 `kernel1`、再写 `ubi0`；无 UBI：**只写 `kernel1`，ubi0 不动** | 「强制擦除重建」默认不勾选：先校验卷表/VID 类型兼容，兼容才就地重写 `rootfs`（`ubi-wipe`，211 MiB），不兼容自动整片重建；勾选则直接整片重建（`ubi-rebuild`）。写完按内核视角回读自检。旧 overlay 一律不保留 |
| 清空配置 | 不收包 | 只释放 `rootfs_data` 已映射的 PEB（`ubi-clear`） | 卷表、`rootfs`、`kernel1` 都不动，等价 `factoryreset` |

两张传包的卡都先完整上传、逐项校验（CONTROL/BOARD、FIT、
内嵌 DTB 对表、容量、ZTE 头），再单独确认（`/api/confirm` 带 token + 包 SHA256），
**确认前不擦除任何一块**。

裸 `.itb` 直接刷槽时，服务端会先补 480 B ZTE 头再校验：头模板取自真机镜像
（`tools/mk_sg350h_kernel0_img.py` 里那份，magic/CRC/槽表已对真 zxboot 验证过），
只改 6 个字段——`0x54` 整槽长度、`0x58` FIT 长度、`0x60` FIT 的 CRC32、`0x64`/`0x6c`
rootfs 偏移与长度置 0、`0x68` 总长度——其余逐字节照抄，FIT 整体后移到 `+0x1e0`。
所以页面确认时看到的是**补头之后**的 SHA256，与本地文件哈希不同，这是预期的。
只对启动槽（`kernel0`/`kernel1`）和包上传生效；整片写、数据分区不会补头。

### 内存引导：RAM 启动（诊断用，在「高级功能 → 内存引导」页）

> **状态：2026-12-07 真机已验证可用。** 编译产出的 `*-initramfs.itb` 已在 SG350H 上引导成功：
> 串口可见 `Starting kernel` → `Run /init` → `procd` → shell。U-Boot 手动
> `tftpboot <地址> <镜像>; bootm <地址>` 与本页上传引导最终都进入同一个 `do_bootm`，行为一致。
>
> **进去后访问不到设备，多半是 LAN 地址不对，不是引导失败。** 地址由镜像构建时决定：
> 普通构建是 `192.168.1.1`，CI 注入 `99-zz-debug-board` 的调试构建是 `10.10.10.21`。
> 串口敲 `ip -4 a` 看 `br-lan` 的实际地址再访问，不要把 IP 写死。
>
> 只收**自带 rootfs 的 initramfs**（kernel + cpio.gz rootfs + dtb 都在 FIT 里）；rootfs 在
> NAND UBI 里的 `sysupgrade.bin` kernel FIT 会被拒绝——它没有 ramdisk，内存里没有 `/` 可挂。
> 这一条路径不写 Flash，试错最坏结果是停在 U-Boot，断电重启就回到已安装系统，不会变砖。

「刷临时内存系统」把 initramfs 写进启动槽、掉电后还在；「引导内存系统」改用另一条
路径：把同一个 FIT 留在 RAM 里，直接调用驻留 U-Boot 的 `bootm` 跳进去，**不碰 Flash、
不改 bootcmd/env**。进去做什么都行，断电或重启自动回到已安装系统——适合只想在内存
系统里看一眼、不想覆盖启动槽的场景。它一个字节都不写，所以校验通过即刻引导，
不要第二次确认。

- 入口：`POST /api/ram-boot`，一次上传整个 FIT。**直接收裸 `.itb`**（OpenWrt 产出的
  `immortalwrt-…-initramfs.itb`，FIT 魔数在文件开头）——这条路径不经过 zxboot，不需要
  480 B 槽头；带槽头的同款也认，会自动剥到 FIT。理由在 zxboot 自己身上：它也是把 FIT
  从 `+0x1e0` memmove 到 `0x88000000` 之后才 `bootm`，即 `bootm` 从来不读那个头，
  头只是 zxboot「读槽」这一步的容器格式。RAM 引导直接给 `bootm` 一个 FIT 指针，
  情形与 zxboot 的第 5 步完全相同。结构校验用 `bw_fit_initramfs()`：必须
  是带 kernel + device tree + **内嵌 ramdisk** 的 FIT（什么都不写 Flash，内核得自带根），
  且 `totalsize` 与上传长度一致；带 squashfs 根、tar 包、U-Boot 包一律拒绝。校验不过
  不引导，也不碰 Flash。
- 定位 `bootm`：不硬编码函数地址。适配器在运行时从 U-Boot 的 cmd_rep 表里按记录
  校验 `name=="bootm"` 与 usage 字符串、并确认 `handler` 落在重定位后的代码窗口内，
  才通过 `bw_ub_call`（恢复 x18=gd）调用 `do_bootm`。任一项不符即拒绝引导。
- 地址：`bootm` 的目标是 RAM 里的 FIT（上传缓冲 `0x93000000` 起），内核由 FIT 自己的
  `load` 地址搬到 `0x88000000` 一带——与 bootweb 自身所在的 `0x93000000` 不重叠。
- 时序：设备先回 202，再在 HTTP 循环外跳转；跳转前摘掉 poll 回调，不给跳转后的
  U-Boot 留下指向已死栈的钩子。`do_bootm` 一旦跳进内核就不再返回，本页随之断连，
  这是**预期现象**，不是失败。若适配器拒绝或 `bootm` 退回，服务回落到 bootcmd，
  `/api/state` 的 `phase` 为 `ram-boot-failed`。
- 限制：这条路径在本机没有接串口的条件下无法验证「是否真的进了 Linux」，只验证了
  路由门禁、镜像定位、cmd_tbl 校验与不写 Flash。第一次用请接串口，看到内核启动日志
  才算通过；万一停住，断电重启即可回到原系统，不需要 TTL 救砖（全程没写 Flash）。

### 为什么首次装 ZWRT 建议先走左边

内存系统自己能建 UBI：它里面的 `sysupgrade` 走 `nand_do_upgrade` → `nand_attach_ubi`，
先 `ubiattach`，失败才 `ubiformat`（唯一一次整片擦），然后 `ubimkvol -N rootfs` +
`ubimkvol -N rootfs_data -m`，再 `ubiupdatevol` 把 squashfs 灌进 `rootfs`。
内核首启挂载空的 `rootfs_data` 时会自己 `create_default_filesystem()` 写好 UBIFS。

所以 `原厂 → ZWRT` 最短路径是：

```text
1. 系统刷写 → 刷临时内存系统（写 kernel0，原厂表下 zxboot 先起它）
2. 重启进内存系统，用它的 sysupgrade 刷正式包（建 UBI + 写 kernel1）
3. 再重启，进 ZWRT
```

代价是两次重启、一次人工上传；换来的是 UBI 全程由设备端 `ubiformat` 建，坏块表、
BBT、image_seq 都由 mtd-utils 负责，bootweb 不参与判断。

### 一条命令刷完：右边那张卡

「刷正式系统」把上面第 1、2 步合成一次：bootweb 自己生成 UBI 流（layout 2 个 PEB +
`rootfs` 静态卷 + 其余好块 EC 头），**不按包里的 UBI 镜像搬运**，而是从 `root` 成员的
squashfs 现算 LEB。

判定与顺序固定：

1. 扫 1688 个 PEB 记坏块，`reserved_pebs` 按**好块数**算；`rootfs_data` 只吃
   **扣掉内核坏块预留后的剩余 PEB**（`CONFIG_MTD_UBI_BEB_LIMIT=20/1024`，约 33 块，再留
   8 块余量）。把好块占满会让卷表 `reserved_pebs` 总和超过 `avail_pebs`，内核
   `init_volumes()` 直接 `-ENOSPC` 拒绝 attach；
2. **先分有 UBI / 无 UBI**（这是 1.4 前后最容易踩的坑）：
   - `root_generated=0`：单槽 ZTE 头且 `rootsz=0`，rootfs 内嵌在 kernel slot 里
     （1.2/1.3/过渡固件/initramfs）→ **只写 kernel1，ubi0 一个字节不动**。这类包启动
     根本不读 UBI，所以 bootweb 的 UBI 写得对不对，历史上一直看不出来；
   - `root_generated=1`：1.4 起的 tar 包（`kernel` 里 `rootsz=0` + 独立 `root` squashfs），
     或带根的单槽包 → rootfs **只在 UBI 里**，UBI 挂不上就一定起不来，继续第 3 步；
3. 「强制擦除重建」**默认不勾选**，先做卷表兼容性检查：
   `rootfs` 必须是 STATIC 卷、`rootfs_data` DYNAMIC、alignment=1、data_pad=0、两份
   layout 都在且 `image_seq` 一致、卷表总和没超过「好块数 − 坏块预留」。**任何一条
   不满足就自动整片重建**——ZWRT 自己 `ubimkvol` 建的是 dynamic `rootfs` 卷，复用那张
   表却写 static VID 头，内核 `check_av` 会报 `bad attaching information, error 3`
   拒绝 attach，设备就反复复位回到 10 秒恢复窗口；
   - 兼容且新 squashfs 的 LEB 数不超过旧 `rootfs` 卷 → **就地重写**：擦 `rootfs` 的
     那些 PEB 写新数据，把旧 `rootfs_data` 已映射的 LEB 擦成空闲块。卷表和
     `image_seq` 都不动（`phase` = `ubi-wipe`）；
   - 否则整片重建：擦掉两段里每一个好块，写 2 个 layout PEB、`rootfs` 静态卷、
     其余好块 EC 头，统一新 `image_seq`（`phase` = `ubi-rebuild`，211 MiB）；
4. 按官方顺序，**先写 `kernel1`**，再按**内核视角**回读自检 UBI：两份 layout 可解析且
   `image_seq` 一致、卷表两条记录 CRC 正常且类型匹配、能找到同类型的真实 `rootfs` LEB；
   不通过就报错，不假装成功。

**旧 `rootfs_data` 的内容一律不保留**——就地路径也会把它的 LEB 全部释放，只是省掉了
空闲 PEB 的擦除（见下一节）。

第 4 步放最后是有意的：UBI 阶段失败时 `kernel1` 还是原来那个（原厂或内存版），设备
还能起；只有最后一步失败才会失去引导，而那时 UBI 已经是好的。

### 为什么不保留 `rootfs_data`

先分清三层：原厂配置在裸分区 `usercfg`/`middleware`/`wlan`/`osgi0`/`osgi1`/`plugin_data`
（ZWRT 表下就是 `ubiconcat1`，**必然丢弃**）；`rootfs` 卷是只读根（squashfs）；
`rootfs_data` 是 ZWRT 的 overlay（UBIFS，挂 `/overlay`）。

保留 overlay 看着很划算，实际是拿一个**别的版本写出来的 upper 层**去盖新系统：

- overlay 里同路径的文件会盖住新固件的文件。用户以前用 `vi` 改过 `/etc/init.d/xxx`、
  换过 `/usr/lib/lua/...`，新固件里这些文件升级了，但运行的还是旧内容；
- 装过的 ipk 留在 `/usr/lib`、`/usr/bin` 里，`opkg` 数据库却对不上新固件的依赖树，
  库版本不匹配时表现为服务起不来或内核模块加载失败；
- `/etc/config` 里的旧选项新版本可能已经不认，甚至直接拒绝启动（如 `network` 的
  `proto` 变更）；
- 官方 `sysupgrade` **从不整卷保留**：它先把 `rootfs_data` 重建成空卷，再按
  `/etc/sysupgrade.conf` 与 `/lib/upgrade/keep.d` 白名单把配置文件拷回来。旧库、已删包
  的残留、废弃选项都不会跟着走。

在 bootweb 里复刻官方语义需要**读写 UBIFS**（解析索引 B-tree、处理 LZO/zstd 压缩节点、
写回 inode），这是几千行的活，写错就是直接把用户的 overlay 写坏。所以这里只做**丢弃**：
就地路径把旧 `rootfs_data` 已映射的 LEB 全部擦成空闲块，整片路径干脆不写这个卷；无论
哪条，内核首启都会 `create_default_filesystem()` 得到一个空 UBIFS。要保留配置，在原系统里
用 `sysupgrade` 做——那是它本来的职责，而且它有备份校验和失败回滚。

### 擦除量和 ZWRT 官方升级的差别

| 场景 | ZWRT 官方 | bootweb |
|---|---|---|
| 原厂 → ZWRT 首次（无 `UBI#`） | `nand_attach_ubi` attach 失败 → `ubiformat` **整片 211 MiB** | `ubi-rebuild`，整片 211 MiB（一样） |
| ZWRT → 新 ZWRT（卷表健康、新包不更大） | `ubirmvol` + `ubimkvol` + `ubiupdatevol`，擦 `rootfs` 卷 + 已用过的 overlay LEB | `ubi-wipe`，擦同样的 PEB（一样） |
| ZWRT → 新 ZWRT（新包更大，卷要扩容） | `ubimkvol` 换大小，仍不整片擦 | `ubi-rebuild`，整片 211 MiB（多） |
| 只清 overlay | `factoryreset` 删文件，不擦 PEB | 「清空配置」卡（`ubi-clear`，只擦用过的块），在「系统刷写」页 |

`ubi-wipe` 沿用了旧的 `image_seq` 和卷表，所以 attach 不会因为序列不一致去清整片；它只
擦 `rootfs` 卷的那些 PEB 和旧 overlay 已映射的 LEB——这正是 `ubirmvol` + `ubiupdatevol`
在设备端碰到的范围。省不掉的只有「新固件比旧 rootfs 卷大」这一种情况：静态卷要扩容，
卷表必须重写，那就回到整片重建。

时间上不要被 211 MiB 吓到：TC58BVG1S3HTA00 是 SLC、128 KiB 块，`tBERS` 约 2 ms、
`tPROG` 约 300 µs，1688 块擦除加写 EC 头是**十几到几十秒**量级，不是几分钟；走 `ubi-wipe`
时只擦几十个 PEB，是秒级。

### 清空配置：不换固件，只清 overlay

这是 `factoryreset` 的等价物，也是唯一一条**不动 `rootfs`、不动卷表、不动启动槽**的写路径：

- 读卷表，找到 `rootfs` 与 `rootfs_data` 两个卷（缺一个就拒绝，说明这不是 ZWRT 系统）；
- 扫 1688 个 PEB，只处理带 `rootfs_data` VID 头（`vol_id` 为该卷、`lnum` 小于其
  `reserved_pebs`）的块和 fastmap 块：擦掉，只写回一条 EC 头，等于把这个 LEB 交还卷内
  空闲池（`phase` = `ubi-clear`，`ubi_cleared` 报告释放了多少块）；
- 其余块——`rootfs`、layout 卷、`kernel1`、本来就是空闲的 PEB——一个都不碰。

内核首启挂载这个空卷时自己 `create_default_filesystem()`，于是配置、装过的 ipk、
`/etc` 改动全部回到默认，`/overlay` 是空的。代价是十几到几十个 PEB 的擦除（overlay
通常只用了这么多），不是 211 MiB。

严格说 bootweb 做不到「删文件不擦 PEB」：它跑在 U-Boot 里，没有 UBIFS 驱动，无法逐个
删除 overlay 里的目录项。“丢弃卷”是 UBI 层面的等价操作——卷记录保留、已映射的 LEB
交还，效果与 `factoryreset` 之后首启重建 overlay 一致；擦的也只是这些 LEB 所在的块。

### 为什么没有「重建 UBI」卡

ZWRT sysupgrade 的 rootfs 是 UBI 里的 `rootfs` 卷（`kernel1` 的 FIT 只有内核与 DTB，
没有 ramdisk / initramfs）。把两个拼接半区格式化成空 UBI 会连 rootfs 一起擦掉，
内核起来后 `root=ubi0:rootfs` 打不开，只能回 bootweb 窗口重刷。所以这个操作被刻意移除：
恢复出厂配置用「清空配置」卡（只释放 `rootfs_data` 映射的 LEB，保留卷表与 rootfs），
换系统用「刷正式系统」卡。

### 回到原厂

最稳的是把原厂整片 dump 写回去（`padbad` 或 `oob`，覆盖 0x0–0x10000000），
它同时包含 `boot`（含 env，所以 `bootcmd` 自动回到 `zxboot`）、`kernel0` 和
`usercfg…plugin_data`，等于一次回到出厂。写完后 bootweb 已不在 flash 里，重启即进原厂；
需要恢复页时再重装一次。只按分区写回也可以，但别忘了 `kernel0`（0x200000，32 MiB）
和 `parameter tags`，否则原厂照样起不来。

### 关于 bootcmd

默认就是 `zxboot`，**不要为了进系统去改它**。页面的「恢复系统启动命令」写回的值固定是
`zxboot`——不拼 `mtd read kernel1 …` 的链式命令，因为 `zxboot` 自己会跟着可用槽位走，
手写的链反而会在换镜像后过期。

页面只提供一个可选项：**开机要不要先停在恢复页**。

```text
zxboot
nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot
```

第一行是默认，不进本页；第二行开机多 10 秒窗口，没人访问 `/recover`、也没按住 Reset 3 秒就超时回系统。不想等就随时点
「恢复系统启动命令」退回 `zxboot`。

下拉只把结果填进文本框，还要再点「写入 bootcmd」才落盘。系统启动段固定 `zxboot`，
页面不提供「直接读 kernel1」之类的替代写法（原因见下一节）。如果设备上现有的系统段
是自定义命令，页面会原样保留它，只在前面加/去掉本页链，不会改写成 `zxboot`。

### `zxboot` 到底做了什么（反编译结论）

`zxboot` 不是「一条 `mtd read` + 一条 `bootm`」，它按 `kernel0`、`kernel1` 两槽依次做：

1. `mtd read <part> <addr> <off> <size>` 读分区（格式串在 `0x88082f6b`）；
2. 校验 ZTE 头四个 magic（`99999999 44444444 55555555 aaaaaaaa`）与头部 CRC32，失败就清该槽、试下一槽；
3. 两槽都过一遍后，把 FIT 从 `+0x1e0` **memmove 前移到 `0x88000000`**（`0x8804213c` / `0x88042158`）；
4. `env_set("bootargs", …)`，里面带 `kernel%d`、`rootfs%d` 等槽位相关字段（`0x880424c0`）；
5. `bootm 0x88000000#conf@133`（格式串 `bootm 0x%x%s`，地址常量 `0x88000000`；conf 名由 VID 决定，可能是 `131/132/133/133E`，`0x88042524..0x880425e0`）。

所以 `mtd read kernel1 …; bootm …` 不能当 zxboot 的替代：

```text
mtd read kernel1 0x88000000 0 0x2000000; bootm 0x88000000            ← 错，0x88000000 仍是 ZTE 头
mtd read kernel1 0x88000000 0 0x2000000; bootm 0x880001e0#conf@133   ← 能启动，但缺第 4 步
```

`kernel1` 分区的 `0x0..0x1df` 是 ZTE 头，`0x1e0` 起才是 `d00dfeed` 的 FIT。直接
`bootm 0x88000000` 会拿 `0x99999999` 当镜像 magic，报 `Wrong Image Format`。写成
`+0x1e0` 虽然能启动，但绕过了第 2 步的头校验与双槽回退，也没有第 4 步的
`setenv bootargs`，换槽或换镜像后就失效——它只是同一件事的残缺复制，没有独立用途，
所以页面不把它做成选项。

## 首次真机 bring-up 检查单

1. 串口应有 `[bootweb] uboot gd=0x…`、`reloc off=… addr=…`——若 gd 不在
   0x9E000000..0xA0000000，说明这台机器 DRAM 顶端不同，把日志发回来重新校准门限。
2. `[bootweb] mtd candidates=` 至少 1，`rd rc=0`，BTL sha256 与上面指纹一致。
3. `[bootweb] sg350h layout id=2`（ZWRT）或 `3`（原厂）。
4. `eth0 mac=…` 与机身标签一致；窗口内 `ping 192.168.1.2` 应回显（ICMP 由 lwIP 应答）。
5. 10 秒内打开 http://192.168.1.2/recover；应 302 跳到 `/`，设备信息页显示 SG350H、布局说明和「进入方式：HTTP /recover」。
   直接开 http://192.168.1.2/ 只会得到 403 提示页，这是防误触发的设计；换成窗口内按住 Reset 3 秒，页面「进入方式」应显示「Reset 按键（按住 3 秒）」，串口与 `/api/log` 都有 `entry: reset-key`。

## 自升级（web 通道）

首次刷入必须经原厂 U-Boot 控制台（下文流程）；之后 bootweb 自身可以通过网页升级，无需再接 TTL。

只有一个镜像：

| 镜像 | 构建 | 写窗口 | 用途 |
|---|---|---|---|
| `out/bootweb-sg350h.img` | `tools/build.py --zig ... --sg350h` | bootweb 窗口 + 裸分区恢复（受保护表限制） | 安装与网页自升级都用它 |

写 U-Boot 区的那两档另行打包，产物名带档位（`bootweb-sg350h-ubootcode.img` /
`bootweb-sg350h-ubootwrite.img`），见上文「三档」。

擦/写回调始终存在，SG350H 有两条独立的写路径：**自升级**只碰 0x4300000..0x4700000；**裸分区恢复**（`/api/upload/restore/...`）按分区写，只被 `allowed()` 挡在 BTL/U-Boot 代码区（0x0..0x180000）之外。整包 `bw_execute()` 对两种 SG350H 布局仍然一律拒绝。擦/写入口来自运行时发现的 `mtd->_erase`(0x70)/`_write_oob`(0xa0)，指针只做了映像范围校验——**首次自升级请接好串口并备好 tftp**，写 ABI 偏移不符会让目标写坏，恢复只能靠 TTL + tftp。

自升级流程（POST /api/upgrade，网页「bootweb 自升级」控件）：

1. 校验 uImage 头（magic/头 CRC/长度/load=ep=0x93000000/数据 CRC/type）；
2. 目标地址 ≥0x4300000、镜像末尾 ≤0x4700000；未对齐的地址自动**向上**取整到下一个 128 KiB 块首，低于下限/超出上限/不是十六进制则改到最近的合法值（页面地址框在失焦、回车、选好镜像时都会这样改写，并在括号里写明原因，如「未对齐，已改为 0x4320000」），不报错；
3. 紧凑写入：镜像第 k 块落到从目标地址起的第 k 个**好块**，坏块跳过而不是拒写——`bootcmd` 的 `nand read` 走 `nand_read_skip_bad`，也是按好块顺序读，两边一致才能把镜像拼回去。窗口内好块不够放下镜像时拒绝并提示换一个更靠前的地址；
4. 按同样好块顺序整块回读 SHA256 校验。默认目标 **0x4300000**；高级模式 `POST /api/upgrade/<十进制地址>` 可选窗口内其它地址（如 0x4500000 存第二份）。写入本身不动 bootcmd；勾选「升级后自动检查并补上」时，升级完会读当前链——没有就按目标地址前置，地址不同就只替换偏移，地址相同则一个字节都不写。

没有暂存副本：写失败或回读不符时目标即不可用，须用下面的 TTL + tftp 流程恢复。状态页 phase：`upgrade` → `complete` → `upgrade-done`；失败为 `upgrade-failed`（错误显示在 error 字段）。页面「升级后自动检查并补上 bootcmd」默认勾选：升级完成会读当前 bootcmd，没有链就按目标地址前置 `nand read … <目标地址>; bootm 0x93000000`，已有链但地址不同只替换偏移，地址相同则不写。写 env 前，本浏览器第一次会弹出完整命令确认一次（记住后不再问，取消则不写、只记日志）；env CRC 异常时拒绝。

### 写坏后用 TTL + tftp 恢复（U-Boot 提示符）

若 0x4300000 写坏（bootm 启动失败停在提示符），电脑起 TFTP 服务、放好 `bootweb-sg350h.img`，重新刷入：

```
tftpboot 0x93000000 bootweb-sg350h.img
nand erase 0x4300000 0x400000
nand write 0x93000000 0x4300000 0x80000
nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000 serve
```

长度以 `mk_sg350h_img.py` 打印的 `nand write` 长度为准（最小 0x80000）。这一步与「首次刷入」相同，不需要设备上已有的副本。

## 环境变量（bootcmd）写入

env（512 KiB @0x180000）是单副本、CRC 覆盖整块、没有 `envver`，所以 D840N 的 128 KiB 模板修复对它无效——
`/api/env-repair` 在两套 SG350H 布局上都直接拒绝，即使写版固件为 bootcmd 编辑器打开了 `BW_CAP_ENV_REPAIR`。

写 bootcmd 有两条路：页面（写版固件，见上一节）或 TTL `setenv bootcmd ...; saveenv`。两条路都只改这一个
变量、保留其余厂商变量；页面这条路会重算整块 CRC 并回读校验，串口那条由 U-Boot 自己存。
