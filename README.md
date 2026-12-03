# SK-D840N bootweb

这是独立的轻量恢复程序开发版本，不是可刷 U-Boot。

已实现单页前端、无操作系统的 HTTP 服务、lwIP TCP 桥、更新包校验、固定目标 NAND 擦写引擎、单任务状态机和离线工具。厂商接口仍未完成实机适配：`adapter/vendor_unverified.c` 始终拒绝启动，不包含可用的 Flash 驱动地址。

**尚未完成原生常驻恢复。没有生成持久化补丁、修改设备分区、擦写设备或重启设备。** `.build/bootweb-unadapted.bin` 不能当作 `uboot.bin`、串口救援镜像或 Linux 内核使用。

## 已实现与仍缺少的部分

| 部分 | 当前状态 |
| --- | --- |
| 单文件 HTML | 构建时把 `web/` 的 HTML/CSS/JS 折成一个文档，小于 48 KiB（32 KiB → 40 KiB → 48 KiB，随分区卡片、bootcmd 编辑器与重建 UBI 逐次放宽；当前约 43 KiB），无框架、CDN、外部字体或外部资源 |
| 校验核心、任务状态机、擦写引擎 | 可编译；仅在电脑内存 NAND 模型上验证 |
| 原生 HTTP 服务 | 已用同一份 C 代码测试上传、确认、断连与写入期间的状态查询 |
| TCP 网络栈 | 实际 lwIP 代码通过内存以太网测试；没有测试设备 DMA/网口 |
| 厂商薄适配层 | 尚未接通；重定位、缓存、原始收帧、ECC/BBT、看门狗都待验证 |
| RAM 入口与 Reset 入口 | 四参数命令入口与连续按住 3 秒逻辑已实现；地址、按键 GPIO 和电平未实测 |
| U-Boot 更新包生成 | 工具已实现；不等于生成了含 bootweb 的可启动 U-Boot |
| 常驻补丁 / 241 MiB 根分区 | 未实施，必须先通过 RAM 实机验证 |
| 4 MiB Linux 后备 | 仅实现硬体积检查；现有样本超限，没有划恢复区 |
| F7005 标准 sysupgrade / 在线生成 UBI | 已实现；旧 8 分区布局已实机验证；5 分区布局（bootweb @`0x4C0000`、kernel @`0x700000`、ubi @`0x1700000`）已实机验证，rootfs_data 1760 LEB、overlay 可用 190.2 MiB |

实现按“未知即拒绝”处理。配置文件、上传内容、测试通过结果均不能解锁厂商适配层。

## 在当前 Windows 工作区构建

依赖：Python 3.13、Zig 0.14.1、lwIP 2.2.0。构建脚本不下载安装软件，不连接设备。Capstone 和 IDA 仅用于可选的静态逆向，不是编译恢复程序的依赖。

当前已验证的路径：

```powershell
Set-Location 'C:\UGit\openwrt\SK-D840N\ci-build-repo'
$env:PYTHONUTF8 = '1'
& 'C:\Python313\python.exe' 'C:\UGit\openwrt\SK-D840N\ci-build-repo\bootweb\tools\verify.py'
```

该命令重新编译生产校验库、独立的合成基底测试库、原生 HTTP 测试库、网络测试库和 AArch64 ELF；运行全部离线测试，并写入 `.build/offline-verification.json`。主机测试库启用 UBSan trap；原生程序保留 `x18`，所有 C 代码启用警告即错误。

Zig 默认路径为 `bootweb\.build\toolchain\zig-x86_64-windows-0.14.1\zig.exe`；lwIP 默认来自相邻 `uboot-an758x\lib\lwip\lwip\src`。也可显式传入 `--zig`、`--lwip-dir`。只选取 BSD 网络栈源码，没有链接该目录中的 Airoha 板级驱动。依赖指纹见 `tools/dependencies.lock.json`。

分开构建和测试：

```powershell
& 'C:\Python313\python.exe' 'C:\UGit\openwrt\SK-D840N\ci-build-repo\bootweb\tools\build.py' --test-core --test-net --test-service --ubsan
if ($LASTEXITCODE -ne 0) { throw '构建失败' }
& 'C:\Python313\python.exe' -m unittest discover -s 'C:\UGit\openwrt\SK-D840N\ci-build-repo\bootweb\tests' -v
```

`verify.py` 将跳过测试视为失败，退出码 0 只表示离线检查通过。报告中的所有硬件验收与可刷标志仍为 `false`。

### 构建 F7005 刷入镜像（Linux）

```bash
cd bootweb
python3 tools/build.py --vendor-write --f7005 \
    --f7005-base <设备 0x0..0x20000 的 sha256>   # 可省略
python3 tools/mk_f7005_img.py
```

`--vendor-write` 已隐含 `--vendor-ram`；`--f7005` 选择 F7005 布局；`--f7005-base` 只是把设备 U-Boot 指纹写进页面/`/api/state` 的“基底”字段，省略也能运行，只是页面会显示未知基底并给出警告，不影响 bootweb 启动。

`mk_f7005_img.py` 读取 `.build/bootweb-write-f7005.bin` 和 ELF 入口，打成 legacy uImage（load/entry `0x93000000`），输出 `out/bootweb-f7005-ubi.img`。时间戳默认固定为参考构建值，重复构建字节一致：136,384 B（`0x214c0`）、整文件 CRC32 `0x72ebdb2a`、sha256 `400315cb…a76db07`；需要不同时间戳时加 `--timestamp <epoch>`。页面“设备信息”里的“版本”来自 `BW_VERSION`（当前 `2026.12.01`）。设备侧 `base` 可用 `dd if=/dev/mtd0 bs=131072 count=1 2>/dev/null | sha256sum` 取得（或在 bootweb `/api/state` 的 `base` 字段查看）。

## 本机页面预览

```powershell
& 'C:\Python313\python.exe' 'C:\UGit\openwrt\SK-D840N\ci-build-repo\bootweb\tools\serve_demo.py' --port 8088
```

打开 `http://127.0.0.1:8088`。默认只能上传和校验，确认写入锁定。此服务器只监听本机，未提供设备访问后端，按 Ctrl+C 退出。`--simulate-writes --base-boot <完整已知基底备份>` 也只修改电脑里的稀疏 NAND 模型，不写备份文件或设备。

设备端目标改为 `192.168.1.2:80`（可用 `--ip` 编译期修改，故意避开厂商 U-Boot 的 ipaddr），电脑静态地址 `192.168.1.3/24`。设备 2.5G 口尚未完成 bootweb 实测，不能用本机预览代替这一验收。

SG350H 的入口分两种（`--probe-ms`，默认 5000）：

| 入口 | 行为 |
|---|---|
| `bootm 0x93000000`（bootcmd 写法） | 静默监听：5 秒内只有 `GET /recover` 激活服务（随后 302 到 `/`）；其它请求一律 403 且不延长窗口；窗口到点返回，bootcmd 继续 `zxboot` |
| `bootm 0x93000000 serve` | 常驻服务，TTL 手动进入，不设窗口 |

窗口内 ICMP 由 lwIP 应答，`ping 192.168.1.2` 可先确认设备在线；`POST /api/boot`（页面「启动已安装系统」）不写 flash、不重启，直接把控制权交回 bootcmd。

## 更新包工具

校验现有系统包，不会刷机：

```powershell
& 'C:\Python313\python.exe' 'C:\UGit\openwrt\SK-D840N\ci-build-repo\bootweb\tools\package.py' inspect 'C:\path\immortalwrt-sk-d840n-sysupgrade.bin'
```

`make-uboot` 仍做完整 boot 区比对，但 bootweb 已不接受 U-Boot 包（校验阶段直接返回 `U-Boot updates are not supported`），因此该命令只用于检出候选镜像对受保护字节的改动，不会产出可刷写包。

```powershell
# 仅在已有经过审查的候选 boot 镜像时使用，不会自动制作常驻补丁。
& 'C:\Python313\python.exe' 'C:\UGit\openwrt\SK-D840N\ci-build-repo\bootweb\tools\package.py' make-uboot --current-boot 'C:\path\current-boot.bin' --candidate-boot 'C:\path\candidate-boot.bin' --output 'C:\path\uboot-update.candidate.tar'
```

工具拒绝覆盖已有输出，拒绝全量 boot 载荷、未知基底和保护区变化。校验通过只证明格式与哈希一致，**不证明候选程序能启动，也不证明 BTL、ECC 或串口救援兼容**。

现在有四张分区表：`d840n-ubi`（D840N V13 现役：boot 2M、bootweb 1M、kernel 16M、dtb 1M、ubi 236M，无 factory；5 个业务分区 + 只读 env 节点）、`f7005`（F7005MV3：u-boot 3M、others 2M（尾部 256K 放 bootweb）、parameter tags 2M、kernel 16M、ubi 233M；5 个业务分区，whole flash 视图可选，DTB 由 FIT 携带、仅校验）和 `sg350h`（SG350H/ZWRT：boot 2M、ubiconcat0 32M、kernel1 32M、others 6M、parameter tags 4M、ubiconcat1 179M、GN25L95_datas 1M；7 个分区，无 mtd alias、`/chosen` 不带 bootargs，ubi0 是 ubiconcat0+ubiconcat1 的 concat 共 211 MiB）、`sg350h-stock`（SG350H 原厂 14 分区：boot 2M、kernel0 32M、kernel1 32M、others 6M、parameter tags 4M、usercfg 8M、middleware 4M、wlan 4M、phoneapp0/1 各 2M、osgi0/osgi1 各 30M、plugin_data 99M、GN25L95_datas 1M；表值取自原厂 env 的 mtdparts 并与 kernel0 DTB 的 `/part@256` 逐项对齐，根 compatible 为 `zte,133`，128 MiB SKU 的 `/part@128` 兄弟表不校验）。F7005 的 bootweb 链接在 `0x93000000`，上传缓冲 120 MiB；UBI 改为逐 PEB 流式生成，整包上限约 120 MiB。两边 root 镜像成员统一为 `rootfs.ubi`，同时接受官方 `sysupgrade.bin` 里的 `root` 成员（无需重打包）：root 是裸 squashfs 时，设备端按 libubigen 格式现场生成 UBI（`rootfs` 静态卷 + 空 `rootfs_data` 动态卷，首启格式化）；root 已是 `UBI#` 时原样写入。D840N 的 `current240`/`native241`/`recovery237`/`factory217` 历史表已删除；仍在使用旧表的设备必须先用当前表整机重刷。真实设备布局由 NAND 内容决定，不能通过网页或 `--layout` 开关改变。

`sg350h` 与 `sg350h-stock` 的**整包写入**目前只做识别与校验（裸分区恢复是独立路径，见下节）：`sg350h-stock` 的 FDT 门禁按 `whole` reg 大小在 256 MiB 表上选择并逐项核对 15 个节点，`bw_validate()` 在门禁通过后明确拒绝（14 分区恢复写入器未实现）、`bw_execute()` 直接返回 `SG350H vendor layout is validation-only`。两套表物理上互为覆盖（原厂 kernel0 正是 ubiconcat0，原厂 usercfg..plugin_data 正是 ubiconcat1），写入策略（两套 SG350H 布局统一，2026-12-03 修订）：**唯一**的保护区是 U-Boot 代码区 0x0..0x180000（BTL + u-boot.bin，写坏就失去唯一的片上写入器；env 0x180000..0x200000 可写，改 bootcmd 是写 boot 分区的主要用途）；其余全部可由写版固件的裸分区恢复写入，**包括 others 里 0x4300000..0x4700000 的 bootweb 自身**（服务从 RAM 运行，擦写它不会中断本次操作，但下次启动跑的是备份里的字节，需要重新刷 bootweb）。确需重写引导链的人可用 `--allow-uboot-write` 自行编译解锁。已用本机 kernel0 备份中全部 6 个原厂 DTB 实测：6 个均通过 `sg350h-stock` 门禁并被拒绝在写入器，ZWRT 的 `sg350h-inner.dtb` 在 `sg350h` 下通过、在 `sg350h-stock` 下报 `wrong FDT board`。注意原厂 kernel0 的 FIT 内嵌 6 个 flat_dt，而包级 DTB 提取只接受单个 flat_dt，原厂整机 FIT 尚不能直接作为包成员（后续恢复包格式会显式携带选定 DTB）。`sg350h` 的 7 分区 FDT 门禁（两套控制器视图与 `/ubi-concat` 都会逐项核对）、包结构与容量（kernel1 ≤ 32 MiB、root ≤ 211 MiB）均生效，root 要跨 ubiconcat0/ubiconcat1 两段物理区按 PEB 重放，写入器尚未实现，任何包都不可能走到擦除。该布局的 env 是 0x180000 起 512 KiB 单副本（CRC 覆盖整块、无 envver），既不是 D840N 的 128 KiB 块也不能用它的模板修复（`/api/env-repair` 对两套 SG350H 布局直接拒绝，即使写版固件为 bootcmd 编辑器打开了 `BW_CAP_ENV_REPAIR`）；设备只读地报出这一块的 CRC（`/api/state.env` 的 `known`/`crc_ok`，`/api/bootcmd` 同），改 bootcmd 走 `POST /api/bootcmd`，只动这一个变量、其余变量逐字节保留，见「bootcmd 编辑器」。构建：`tools/build.py --sg350h --vendor-ram` 产出真实设备镜像（运行时发现路线 + BTL 指纹门禁 + 运行时 stock/ZWRT 布局识别，全部写入 fail-closed），`tools/mk_sg350h_img.py` 打包 uImage，首次刷入经原厂 U-Boot 控制台完成，步骤见 `docs/INSTALL-SG350H.md`。页面左栏可在原厂 14 分区表与 ZWRT 7 分区表之间手动切换（`GET /api/layouts` 一次取回两张表），同一份包也可分别按两套表校验（`/api/upload/stock`、`/api/upload/zwrt`）；加 `--vendor-write` 构建（`out/bootweb-sg350h-upgrade.img`）即开放写路径——adapter 侧窗口是 **0x180000 以上的整片**（`BW_WRITE_START` 取 `BW_ENV_SG350H_OFFSET`、`BW_WRITE_END` 取 `BW_FLASH_SIZE`；0x0..0x180000 的 BTL/u-boot.bin 永不在任何窗口内），bootweb 自升级、裸分区恢复、bootcmd 编辑器与重建 UBI 共用这一条写路径，每个分区是否可写仍由同一张保护区表决定（整包 `bw_execute()` 仍拒绝两套 SG350H 布局）。`/api/upgrade` 校验 uImage → 写 0x4500000 暂存槽回读校验 → 重写运行槽 0x4300000，暂存副本保留作 TTL 救砖回退；`--sg350h-base <SHA256>` 覆盖 0x0..0x20000 BTL 指纹（默认取本机实测值）。

NAND 载体有两种（2026-12-03）：SPI-NAND（`spi-nand0`，2 KiB 页 / 128 KiB 块，128 B OOB）
与并行 NAND（`nand0`，同页块粒度，64 B 或 128 B OOB）。运行时发现按"页/块 = 2 KiB/128 KiB +
OOB 64/128 B + 256 MiB"放行两种组合，并把命中的 `mtd geo=… name=…` 打到串口；格式不符时
改打 `mtd-shape …` 供现场判断是否要新增 profile。`struct mtd_info` 的字段偏移与驱动无关，
所以同一组 0x70/0x98/0xa0 偏移对两家都成立；OOB 大小不参与写路径（`MTD_OPS_PLACE_OOB`
由驱动放 ECC）。未接受 4 KiB 页/256 KiB 块与 128 MiB SKU（分区表是 DTB 的 `/part@128`）。
并行 NAND 的写路径待真机复验 ECC 放置。

### SG350H 分区与 bootweb 占位

![SG350H 分区与 bootweb 占位](docs/bootweb-layout-sg350h.svg)

bootweb 住在 **others 分区尾部的 4 MiB 窗口 0x4300000..0x4700000**（others 起址 0x4200000 的 +1 MiB 处）。
原厂在这段只写 others 开头的 120 字节 tag 和 +0x580000 的 ZXICVID 块，中间 4 MiB 两套布局都不用，
所以刷它不影响系统启动；反过来，恢复 others 时必须跳过这个窗口，否则运行中的恢复镜像会把自己擦掉。

#### 两套分区表（同一份镜像，运行时按 0x200000 首页内容识别）

| 起始 | 大小 | 原厂 `sg350h-stock`（layout 3） | ZWRT `sg350h`（layout 2） | 写入策略 |
|---|---|---|---|---|
| 0x00000000 | 2 MiB | `boot`（含 `env` 512 KiB @0x180000） | 同左 | 0x0..0x180000 **锁定**；env 可写（改 bootcmd） |
| 0x00200000 | 32 MiB | `kernel0` | `ubiconcat0` | 可写：`kernel0` 由 `nand read` 紧凑读，padbad/skipbad 均可 |
| 0x02200000 | 32 MiB | `kernel1` | `kernel1` | 同上 |
| 0x04200000 | 6 MiB | `others` | `others` | 可写（含 0x4300000 的 bootweb，覆盖后需重刷） |
| 0x04800000 | 4 MiB | `tags`（parameter tags） | 同左 | 可写，固定偏移读：仅 padbad |
| 0x04C00000 | 179 MiB | `usercfg` … `plugin`（8 个分区） | `ubiconcat1` | 可写，MTD 后备：padbad/skipbad 均可 |
| 0x0FF00000 | 1 MiB | `vid`（ZTE 名为 `GN25L95_datas`） | 同左 | 可写，固定偏移读：仅 padbad |

两套表**物理上互为覆盖**：原厂 `kernel0` 就是 ZWRT `ubiconcat0`，原厂 `usercfg..plugin` 就是
ZWRT `ubiconcat1`；`0x0..0x4C00000` 段完全同址，差别只在名字和语义（原厂按分区直读，ZWRT 把两段拼成
211 MiB 的 `ubi0`）。运行时读 0x200000 首页：`UBI#` → layout 2，ZTE 头 `99999999 44444444 55555555 aaaaaaaa`
→ layout 3。选错表只会被校验拒绝，不会写错位置。

原厂 179 MiB 段内的 8 个分区：

| 起始 | 大小 | 名称 |
|---|---|---|
| 0x04C00000 | 8 MiB | `usercfg` |
| 0x05400000 | 4 MiB | `middleware` |
| 0x05800000 | 4 MiB | `wlan` |
| 0x05C00000 | 2 MiB | `phoneapp0` |
| 0x05E00000 | 2 MiB | `phoneapp1` |
| 0x06000000 | 30 MiB | `osgi0` |
| 0x07E00000 | 30 MiB | `osgi1` |
| 0x09C00000 | 99 MiB | `plugin` |

#### bootweb 自身的两个槽

| 地址 | 用途 | 说明 |
|---|---|---|
| 0x04300000 | 运行槽 | `bootcmd` 里 `nand read 0x93000000 0x4300000 0x40000; bootm 0x93000000` 读的就是这里 |
| 0x04500000 | 暂存槽 | 自升级先写这里并回读校验，通过后才重写运行槽；保留作 TTL 救砖副本 |

镜像填充到 0x40000（256 KiB，正好 2 个 128 KiB 整块，与 `bootcmd` 的读长度一致；实际负载约 189 KiB）；擦除和好块门禁都按**镜像实际覆盖的块**算，
不是整个 4 MiB 窗口。`/api/upgrade` 要求这两块在两个槽里都是好块，否则 fail-closed 拒写——U-Boot 的
`nand read` 遇坏块是紧凑跳过（数据整体前移、不补 0xFF），`bootm` 只会报 CRC 错。`bootcmd` 里的读取长度给到
0x40000，是给后续版本增长留的余量（多读的部分 `bootm` 不解析）。

### 裸分区恢复（SG350H，2026-12-03）

`/api/upload/restore/<分区名>[/<模式>[/<偏移>]]` 接受**单分区备份镜像**（如 `mtd7.bin`、`sg350h_backup_oob.sh` 产出的 padbad 备份），也接受**整片 dump 切出来的一片**。模式判别以文件大小为主判据，服务端的大小表是权威：

| 文件大小 vs 分区 | 判定 | 写入语义 |
|---|---|---|
| 等于分区大小 | padbad（坏块原位补齐） | 文件块 i → 分区偏移 + i×128K（绝对偏移） |
| 更小且 128 KiB 对齐 | skipbad（紧凑写） | 文件块 k → 第 k 个**好块**（跳坏块） |
| 更小但末尾不是整块 | skipbad + 补 0xFF（需 `_pad`） | 最后一块只写文件覆盖的页，其余留擦除态 0xFF |
| 等于 页数×(2048+芯片 OOB) | oob（整片带 OOB 备份） | 逐页剥掉 spare，只把数据写回；spare 开头两字节非 0xFF 的块按坏块跳过 |
| 其它更大 | 拒绝 | 不是整片 OOB 备份；紧凑过的 OOB 备份丢了坏块位置，无法还原偏移 |

**非整块对齐不是拒绝，是可选项**（2026-12-03 修订）：自定义固件很少正好落在 128 KiB 边界上（手上的 kernel1 FIT 是 `0x6ea800`，页对齐但差 `0x15800` 到整块）。擦除按整块，写入按页，所以最后一块只写文件覆盖的页，剩下自然读回 0xFF——「补 0xFF」不需要真的多写一遍。但同样的形状也可能是被截断的 dump，补了就等于把最后一块原有内容抹成 0xFF，因此补不补必须由人决定：页面弹一次确认，请求在模式后加 `_pad` 后缀（`<分区>/<模式>_pad[/<偏移>]`），服务端只在看到这个后缀时接受非整块长度，`/api/state.restore.pad` 报告补了多少字节。整片 dump 切片的最后一片同理，其余片仍必须整块。

OOB 备份只当「坏块名册」用：读 spare 开头两字节（0xFF=好块，其余=坏块）补上设备自己的坏块表——但名册不一定存在，`--bb=padbad` 导出的备份会把坏块连 spare 一起填 0xFF（见下节实测），这时只有设备自己的表在起作用，所以两者必须取并集。名册被读错（stride 或极性不对）会几乎把所有块判成坏块，于是「几乎没写」却回读成功——所以执行器有两条兜底：**一个可写块都没有**直接失败；**OOB 名册把超过 1/8 的块标坏**视为布局不匹配直接拒绝。OOB 本身**不回写**——原厂 OOB 里的 ECC 是纠错前的值，与数据区不自洽，写回去反而危险，而且数据走正常页写路径时驱动会重算 ECC、自己写坏块标记。手记里那份带 OOB 的整片备份也不适合直接回写：它跨全片、也超过上传上限，先按分区偏移切成单片（可保留 OOB）再恢复。

**OOB 大小是芯片属性，不是格式属性**：并口 NAND 常见 64 B，SPI-NAND 为 128 B，少数 2 Gbit 并口片也是 128 B。设备把实时 `mtd_info.oobsize` 放进 `/api/state.oob_bytes`（页面据此识别整片/单分区 OOB 的 stride），`bw_restore_validate()` 也按这个值校验：一份 64 B spare 的 dump 拿到 128 B 的芯片上会被拒绝，而不是整体错页。只有拿不到几何的主机测试才同时探测 64/128。

#### 实测：本机的坏块与 OOB 布局（2026-12-03）

一次真实冷启动把几何和坏块都打了出来，和 `360原厂备份/` 的整片 dump 逐项对得上：

```
nand_base: Toshiba TC58BVG1S3HTA00 256MiB 3.3V 8-bit
nand_base: 256 MiB, SLC, erase size: 128 KiB, page size: 2048, OOB size: 64
denali-nand-dt nand@01000000: chosen ECC settings: step=512, strength=4, bytes=8
Bad eraseblock 446  at 0x0000037c0000
Bad eraseblock 1536 at 0x00000c000000
Bad eraseblock 1537 at 0x00000c020000
```

| 坏块 | 绝对偏移 | 落在 | 分区内偏移 | dump 里 |
|---|---|---|---|---|
| 446 | 0x37c0000 | kernel1 | +0x15c0000（第 174/256 块） | 整块 0xFF |
| 1536 | 0xc000000 | plugin_data | +0x2400000（第 288/792 块） | 整块 0xFF |
| 1537 | 0xc020000 | plugin_data | +0x2420000（第 289/792 块） | 整块 0xFF |

boot / others / tags / vid 一个坏块都没有，「固定偏移读的分区只收 padbad」这条护栏在本机从不触发。dump 里 env 的 `mtdparts` 也与 `BW_SG350H_STOCK_*` 逐项一致（`plugin_data 101376k@0x9c00000` 等），布局常量由现场数据复核过。

**内核槽是紧凑写的**——这次有实测证据，不再只是推断：dump 里的 kernel1 是「480 B ZTE 头 + FIT」，FIT 头 `totalsize=0x1635ba7`、容器 0x1635d87，而内容一直写到 0x1655d87 才结束，差值正好 `0x20000`：写的时候跳过了 446 号块、后面的内容前移 128 KiB。读的时候也必须跳（否则 FIT 中间会多出 128 KiB 空洞、hash 必然过不了），这正是 skipbad 的语义，也是 kernel0/kernel1 两种模式都收的依据。

**`--bb=padbad` 的 OOB 备份里没有坏块名册**：`full_flash_mtd0_oob_padbad.bin` 由 `nanddump --oob --bb=padbad` 生成，padbad 遇到坏块直接吐 0xFF，连 spare 都不读——逐页扫 131072 页，spare[0] 与 spare[1] 的非 0xFF 计数都是 **0**（好块坏块一样）。更直接的证据：坏块 446 与一块擦干净的好块（1538）**64 页 × 2112 字节逐字节完全相同**。所以「整块全 0xFF 就是坏块」在这份 dump 上不成立——它和「从没写过的空块」无法区分，真正拦住 446/1536/1537 的只能是设备开机时自己扫出来的坏块表（两者取并集）。原厂备份工具**不支持 dumpall**（现场确认），所以拿不到真名册：这份 OOB 备份的 spare[0..1] 只能按好块读，坏块由设备开机扫描的坏块表决定；遇到真坏块时擦/写失败会计入 `restore.skipped`，只损失该块，不波及相邻块。用这份 OOB 备份恢复 kernel1 实测结果与 padbad dump 逐字节相同、同样跳过 1 个块。

**spare 布局**（同一次测量，判坏块用）：`0..1` 出厂坏块标记（好块 0xFFFF）、`2..33` 32 B ECC（4×8，step=512/strength=4）、`34..63` 空闲。所以看前两个字节，任一非 0xFF 即按坏块跳过。

**恢复 `boot` 会连 `env` 一起还原**：boot 唯一可写的尾巴 512 KiB 就是 env。原厂 dump 的 bootcmd 指向 `kernel0`，恢复后 bootweb 不再自动启动（它自己在 `others` 的窗口是受保护的，不会被擦掉），要重新写入 bootcmd 或从串口进入。

#### 分区卡片：逐分区上传、模式、刷写与解锁（2026-12-03）

页面左栏是分区表切换（跟随设备 / 原厂 14 分区 / ZWRT 7 分区）和分区索引，右栏每个分区一张卡片：名称、容量、物理偏移、是否固定偏移、该分区的镜像选择、恢复模式与刷写按钮。镜像大小判别在卡片内即时显示（`fileKind()`），上传前先确认补齐，再按同一套 URL 提交；`/api/state.partitions` 仍用于整片备份的切片，卡片数据来自 `/api/layouts`。

只有 `boot` 默认灰显（它含 U-Boot 代码区），点击卡片弹出危险提示、确认后才在本页会话内解锁；解锁只放行这段里的非保护块（即 env），0x0..0x180000 仍由设备端 `allowed()` 拒绝。`tags`/`vid` 是可写的每机数据（parameter tags、GN25L95 校准），从别人的整片备份恢复就会变成别人的值。跨表写入用表名前缀：`/api/upload/restore/<stock|zwrt>/<分区>/<模式>[/<偏移>]`，服务端按该表校验并按该表的偏移执行（两张表物理重叠、保护区相同，只允许这两种组合）。

#### 整片 dump：页面切片、逐分区恢复（2026-12-03）

256 MiB 的整片 pad dump（`full_flash_mtd0.bin`）和页数×(2048+OOB) 的 pad+OOB dump（64 B 时 264 MiB、128 B 时 272 MiB）不用先手动切：页面按文件长度认出整片，用 `/api/state` 里的 `flash_bytes`/`page_bytes`/`erase_bytes`/`oob_bytes` 加分区表把它切成每片 ≤16 MiB 的请求，按分区偏移从小到大依次上传并确认。设备只有 24 MiB 上传缓冲，整片是一次性传不进去的；单片入口就是 `<分区名>/<模式>/<分区内字节偏移>`，偏移必须 128 KiB 对齐，执行器只擦写这一段；最后一片若比整块短（自定义固件），模式加 `_pad` 后缀即可补齐。

**整片只对原厂 14 分区表有意义**：整片 dump 是原厂工具按那张表拍下来的，文件里的偏移只有在这张表下才指对东西。所以「整片备份」这一段只在左栏选「原厂 14 分区表」时出现（`wholeVisible()`），ZWRT 表下同样的字节会落到 `ubiconcat0`/`kernel1`/`ubiconcat1` 上——那等于用别人的分区表覆盖自己的系统，页面干脆不提供：ZWRT 逐个分区恢复，overlay 用「重建 UBI」重置。选错表时页面会明说，而不是把按钮藏起来不解释。

可写性按分区单独算（`partitions[].writable`/`protected`，来自和 `allowed()` 同一份保护区表）：

| 分区 | 可写范围 | 说明 |
|---|---|---|
| `env`、`kernel0/1`、`ubiconcat0/1`、`tags`、`usercfg`/`middleware`/… | 全分区 | 常规数据区 |
| `boot` | 仅 0x180000 起的 512 KiB | 前面 1.5 MiB 是 BTL/U-Boot 代码，锁死；这段正好等于 `env` |
| `others`（两套布局） | 全分区 6 MiB | 含 0x4300000 处的 bootweb：整片恢复会覆盖它，重启后要重刷 |

页面把每个分区减去保护区后的块区间排进计划：同一块只写一次（`env` 已被 `boot` 的尾巴覆盖时自动跳过），任一分区失败立即停止，已完成的分区保持、后面的分区不动。整段包含保护区的请求（老接口、手工拼的 URL）仍会在第一次擦除之前被拒绝。

单分区文件仍然按大小预判模式（设备信息里 `partitions` 现在含 `offset`/`size`/`raw`/`writable`/`protected`），下拉可手动改；手动模式服务端仍按其期望大小重新校验，不符即拒绝。关键护栏：

- **模式跟备份走**：分区大小 → padbad（文件块 i → 分区偏移 i）；更小且块对齐 → skipbad（文件块 k → 第 k 个好块）。两者都是「把这份 dump 原样放回去」，不能互换——把 padbad 备份当 skipbad 写，会在流里多插一个 0xFF 空块，后面全错位；
- **OOB 备份**（`nanddump --oob` / busybox `-o -n`，每页 2048+64）只读 spare 开头两字节认坏块（`--bb=padbad` 的 dump 该处已被填成 0xFF，名册为空，此时全凭设备坏块表），数据照原偏移写，OOB 不回写；页数对不上（少页、或紧凑过的 OOB）直接拒绝，因为坏块位置已经丢了；
- **kernel0/kernel1 两种都收**：U-Boot 用 `nand read`（`nand_read_skip_bad`）按好块顺序读，紧凑写正好把镜像重新拼回去。分区里有出厂坏块时，原厂本来就是紧凑写进去的，也只有紧凑写回才对得上（这正是之前「raw 只收 padbad」卡住的地方）；
- **固定偏移读的分区**（boot 里的 BTL/U-Boot 代码、others 的 tag 与 ZXICVID、vid 的校准块）只接受 padbad：紧凑写会让坏块之后的内容前移一个块，按固定偏移找数据的一方就找不到了。这些分区的内容都在前面、后面基本 0xFF，padbad 也从不吃亏；
- MTD 后备分区（UBI 两半、jffs2 各区）坏块感知，padbad/skipbad 均可；
- **坏块只损失它自己那 128 KiB**：padbad 遇到镜像为全 0xFF 的坏块 → 原位跳过、不擦不写，其余块照原偏移（原厂坏块多落在分区尾部的 0xFF 区，这里最常见）；该块有真实数据 → 第一个擦除动作之前就失败（数据无处可放，宁可失败不可错位，也不把后续块往前挤）；skipbad 则天然让开坏块，把镜像写进好块；
- **skipbad 遇到「新坏块」写到分区末尾即停**：紧凑镜像按备份时的好块数算长度，恢复时分区又多了坏块，镜像尾部就没有槽位。执行器不报错、更不越界写进下一个分区，而是写满本分区就停，把未写入的字节数记进 `restore.truncated`、并用 `restore.truncated_ff` 标明这段原本是否全 0xFF（是则只是填充，无影响）。上传校验完成后、确认写入前，设备会先统计该分区现有坏块（`restore.bad`）；`坏块×128 KiB + 镜像 > 分区` 时页面弹窗提示超出多少，用户仍可强行写入，结果就是「写到分区结束停止」；
- 计数 `restore.skipped` = 跨度内未写入的坏块数（skipbad 下就是镜像要占用的那一段里的坏块数），页面日志同步一行。跳过 = 保留旧内容：`dd`/`nand dump` 按固定偏移读会看到旧数据，`nand read` 会紧凑前移——两种读法下其余块的位置都不变；
- 写前擦除**本片**涵盖的全部好块（旧 jffs2/UBI 节点不得残留），写后逐块回读 SHA256，保护区哈希审计照常——分片恢复不会碰片外的块，所以一片失败也只影响这一片；
- 单分区文件超过 24 MiB（`kernel1` 32 MiB、`ubiconcat1` 179 MiB）时页面自动切片走同一套偏移接口；**skipbad 紧凑备份不能切片**（紧凑写依赖整份镜像的坏块分布），超过上限只能改用 padbad/整片备份；
- `env`（0x180000，512 KiB）单独作为可恢复单元开放——回写整块用它，日常改 bootcmd 用卡片上的编辑器（只动一个变量，见「bootcmd 编辑器」）；`others`/`boot` 不再“整段可写”：页面只排它们的可写块区间，含保护区的整段请求仍会在擦除前被 `allowed()` 拒绝；
- U-Boot 侧注意：`nand read`（`nand_read_skip_bad`）遇坏块是**紧凑语义**（数据前移、不填 FF），坏块进入 bootweb 镜像区间会使加载镜像错位，uImage CRC 拒绝执行——这正是自升级强制两槽全区好块、暂存槽作 TTL 回退的原因。

#### 左栏两个页面，两张表两种密度（2026-12-03 修订）

左栏顶部是页面切换：**分区刷写**（默认）与 **bootweb 与 bootcmd**。设备只服务一个文档，所以这是显示切换，不是跳转——切回来时文件选择、日志都还在。

- **原厂 14 分区表：没有高级模式**。十五张卡片就是这一页的内容（原厂机就是靠逐个分区救回来的），全部常显，勾选框、一键解锁/一键恢复同时在场；「整片恢复」在卡片下面，默认展开。
- **ZWRT 7 分区表：默认只给 `kernel1` 一张卡 + 重建 UBI**，其余分区收在右上角「高级模式」里（`localStorage` 记住，`bootweb-advanced`）。ZWRT 的日常操作就是换系统槽或重置 overlay，七张卡没有额外信息。

整片恢复和分区卡片共用同一套上传、切片、确认、回读代码，只是入口不同；每张卡片有一条**自己的进度条**（见下）。

#### 整片恢复：先选文件、先看 bootweb（2026-12-03 修订）

「整片恢复」区块里是一个**「选择整片备份文件…」按钮**（原生的 file input 藏在后面），选完立刻显示文件名与大小、识别结论，并按原厂 14 分区表把可写分区自动打钩。

识别之后、按钮可用之前，页面先看这份 dump 里的 bootweb 窗口（`0x4300000..0x4700000`，整片 dump 的偏移就是 Flash 偏移，所以可以直接从文件里取那 4 MiB）。窗口是空的就写明：**恢复会把 bootweb 抹掉，重启回不到本页，结束后到「bootweb 与 bootcmd」页重刷**，并给出「同时把 bootcmd 改成系统启动命令」的勾选框——勾了就在整片写完后把 bootcmd 改回系统命令，重启直接进系统。点「恢复整片」时会**再扫一次**（文件可能被换过），确认框按扫描结果分两种写法。

#### 每个分区各自的进度（2026-12-03 修订）

写入是一片一片上传的（单包 ≤16 MiB），所以「设备已经收下这一片的多少字节」就是该分区的进度：`runPlan()` 把 `卡片 → 进度条` 传进去，上传回调直接更新那张卡的 `<progress>` 和一行小字（`上传 3.2 / 6.0 MiB`、`写入 0x4300000 · 分片 2/3`、`完成：写 6.0 MiB`）。一键恢复、整片恢复都一样：轮到谁谁动，先前完成的停在 100%，失败的那张写 `失败：…`。底部仍保留整体状态与日志，但不再是唯一的进度来源。

#### 勾选、一键解锁、一键恢复（2026-12-03）

每张分区卡片带一个勾选框（`showAll()` 为假时没有卡片，勾选框一并隐藏），按钮区两个动作：

- **一键解锁（不勾选）**：把所有灰显分区一次解锁，**只解锁、不打钩**。解锁是「我知道这一片有风险」，不是「我要写它」，所以两者必须分开；单个分区卡片上的「解锁」也是同样语义（`unlock()` 顺手把该分区勾选清成 false，避免解锁动作顺带把分区带进一键恢复）。
- **整片 dump 自动打钩**：选中一份整片备份后，`autoCheck()` 把所有「未锁定」分区自动勾上（锁定的灰卡保持不勾）。整片备份的意义就是全都恢复，所以默认全勾，但仍可手动取消。
- **一键恢复（勾选的分区）**：按分区偏移从小到大**依次**恢复勾选的分区，逐个走与单卡相同的 URL/切片/确认流程，状态条显示 `一键恢复 i/n`；任一分区失败立即停止，已完成的分区保持、后面的分区不动。设备端没有「批量事务」，所以一键恢复是页面侧的串行循环，不是一次新的原子操作。

#### bootcmd 编辑器（「bootweb 与 bootcmd」页，2026-12-03）

`env` 卡片上不再挂编辑器，只有一个「编辑 bootcmd」按钮，点了切到左栏那一页（`env` 本身仍可按镜像整块刷写/恢复）。编辑器里：`GET /api/bootcmd` → `GET /api/bootcmd` → 文本框 + 本块 CRC 结论 → 改完点「写入 bootcmd」→ `POST /api/bootcmd`（纯文本请求体，≤1024 字节，只接受可打印 ASCII，不允许换行）。

设备端（`bw_env_set()`）的做法是「改一个值、其余原样」：读前 64 KiB 解析出变量表，就地替换/追加 `bootcmd=`，其余变量（`ethaddr`、`mtdparts`、厂商项）逐字节保留，页尾全部写 0，再按 4 字节 CRC 覆盖整块写回并回读校验。拒绝的情况：块 CRC 本来就不对（先修块再编辑，绝不在坏块上叠写）、值超长或含非可打印字符、写闸未开（`can_env` 为 false 的非写版固件）。这是唯一会写 `env` 的日常操作；恢复 `boot` 才会整块替换，见上一节的提醒。

**这一块长什么样**（对着十六进制看就不会误判成"乱码"）：

| 偏移 | 内容 |
|---|---|
| `0x00` | CRC32，小端 4 字节，覆盖 `0x04` 到块尾的全部 512 KiB |
| `0x04` | `k=v\0` 逐条变量，没有 `envver`、没有副本序号、没有结束标记，读到一个空字节就停 |
| 变量表末尾 | 到 `0x7FFFF` 全是 `0x00` |

原厂 15 条按顺序是 `baudrate`、`bootargs`、`bootcmd=zxboot`、`bootdelay`、`ethact`、`ethaddr`、`ext_args`、`fdtcontroladdr`、`ipaddr`、`mtdids`、`mtdparts`、`serverip`、`stderr`、`stdin`、`stdout`。所以用编辑器打开 `0x180000` 会先看到 4 个不可打印字节（原机是 `cb 32 12 8f`，即 CRC `0x8f1232cb`，改完任何一个变量都会变），紧接着是 `baudrate=115200`；`bootcmd` 前面还隔着一条 `bootargs`，它的值尾部粘着厂商固件串（`U-Boot SGUV2.0.0B07 20241014120551 0x200000 0x0 0x83 0x83  UpModeInfo=0x00000040`）——这些都是原厂写进去的，不是损坏，也不该"顺手清理"：`bw_env_set()` 会把它原样保留。

#### 刷写 `others` 前先看 bootweb 窗口（2026-12-03）

`others`（6 MiB @0x4200000）里含着 bootweb：`0x4300000..0x4700000`，也就是分区内 +1 MiB 起的 4 MiB。**写 `others` 就等于写 bootweb**——很多人拿到的 `others` 备份来自没装 bootweb 的机器，那 4 MiB 要么全 `0xFF`、要么全 `0x00`，写进去 bootweb 就没了。

所以选文件时页面自己看一眼：`others` 只能按 padbad（整分区大小）或 oob 上传，字节落在固定偏移，可以从文件里精确取出将要写到 `0x4300000` 的那 4 MiB（`web/core.js` 的 `blankBytes()`，跳过 OOB 的 spare 字节——spare 里是坏块标记，不是内容）。全部是 `0xFF` 或全部是 `0x00` 就判为「无内容」，卡片上直接出现警告条：

- **会刷掉 bootweb**，但本页不受影响（服务从 RAM 0x93000000 运行，擦自己的 flash 副本是安全的）；重启后回不到这一页，**到「bootweb 与 bootcmd」页重刷一次即可**；
- 可选「**同时恢复 bootcmd**」：勾上后，写完 `others` 再把 bootcmd 改回系统启动命令——从当前值里剪掉 `nand read … 0x4300000` 与它后面那句 `bootm 0x93000000`（两句必须一起剪，留一句会跳到 RAM 里的随机内容），剪空了就用该表的默认命令（原厂 `zxboot`；ZWRT `mtd read kernel1 0x88000000 0 0x2000000; bootm 0x88000000`）。**不勾**则 bootcmd 原样保留，重启会去加载空的 `0x4300000`，必须先重刷 bootweb。
- 文件比窗口短（`others` 按固定偏移读，只能是整分区 padbad/oob，这种情况一般到不了）或窗口里有内容时，不显示警告、不做任何额外确认。

判定只对将要落盘的字节做，不看设备上现有的 bootweb：页面不为了这个提示去读 4 MiB flash。

#### bootcmd 自检与「补上启动命令」（2026-12-03）

装好 bootweb 不等于下次还能进这一页：本页是 U-Boot 用 `nand read … 0x4300000; bootm 0x93000000` 拉起来的，而原厂 `bootcmd=zxboot` 会直接启动系统——于是"升级成功、重启后再也见不到页面"，只能靠串口。所以设备自己检查：

- 时机：开机一次、`POST /api/bootcmd` 写入后、`/api/upgrade` 写完全新区块并回读校验后。每次只是 64 KiB 的变量区读取，**不进 `/api/state` 轮询**；
- 判据：值里同时出现 `0x4300000`（读地址）与 `0x93000000`（入口），结果放 `/api/state.bootcmd.{checked,has_bootweb}`；读不到就报 `checked=false`（"未知"），不误报；
- 呈现：缺命令时分区卡片上方直接出黄色横幅和「补上启动命令」按钮，不必先展开 env 编辑器。按钮**重新读设备上的当前值**（不是文本框里的旧值，避免把 `zxboot` 弄丢），拼成 `nand read 0x93000000 0x4300000 0x40000; bootm 0x93000000; <原命令>` 再让你确认完整内容后才写入——新命令在前、原命令兜底，bootweb 镜像坏了仍会回到系统。


#### 重建 UBI（仅 ZWRT 表，2026-12-03）

左栏选 ZWRT 7 分区表时，页面多出「重建 UBI（重置）」一段：确认后 `POST /api/ubi-reset`，设备先回 `202 {"ubi":"accepted"}` 再在服务循环里执行，进度阶段 `ubi` → `ubi-done`/`ubi-failed`。

按 `ubiconcat0`（32 MiB @0x200000）+ `ubiconcat1`（179 MiB @0x4c00000）两段物理区逐 PEB 重放：每个好 PEB 写 `UBI#` EC 头（`vid_off=0x800`、`data_off=0x1000`、CRC 在 +60），**layout volume 只放在拼接区的头两个好块**（卷表 `UBI!` 记录指向 `0x7FFFEFFF`），坏 PEB 原样跳过并计数（`/api/state.ubi_skipped`），最后回读两段头部 `UBI#` 才算成功。`kernel1` 不碰——重刷系统内核由裸分区恢复负责。重建后必须重启（`/api/reboot`）：首启的 `ubimkvol` 会新建 `rootfs_data`，此时系统是空的。原厂 14 分区表下没有这个入口（`0x200000` 那里是 kernel0，`0x4c00000` 起是活系统）。

## 源码与交付说明

- `src/`：校验、任务、HTTP、擦写及按键入口逻辑。
- `include/`：平台与 NAND/原始以太网接口。
- `adapter/`：开发入口、链接脚本、lwIP 桥和锁定的厂商适配占位。
- `profiles/`：社区适配基底、原厂对照及前级静态分析记录。
- `web/`：`index.html`（结构）、`app.css`、`core.js`（切片/格式判别的纯函数）、`app.js`（DOM 与上传）。设备没有文件系统、CSP 只允许内联，所以 `tools/page.py` 在构建时把四者折成**一个**文档嵌入固件；`core.js` 同时被 `tests/page_slice.js` 直接 require，在 node 里对真实分区表跑切片算术，不需要浏览器。
- `tools/`：构建、校验、候选包生成、IDA 分析和后备体积检查。
- `tests/`：合成更新包、内存 NAND、原生 HTTP 与真实 lwIP 的内存测试。
- `docs/ADAPTATION.md`：版本与 ABI 证据，仍需完成的硬件接入。
- `docs/SAFETY-AND-FORMATS.md`：固定布局、格式和写入保护。
- `docs/HARDWARE-TESTS-AND-ROLLBACK.md`：实机门槛、备份及串口回退约束。
- `reports/2026-11-02-offline.md`：本次真实完成的检查与未完成项。

bootweb 自有代码按 GPL-2.0-only 提供；lwIP 继续遵循其 BSD-3-Clause 许可，见 `LICENSES/lwip.txt`。厂商 dump、IDA 数据库、构建产物、设备配置及原厂参数不纳入源码交付。未修改工作区里原有 DTS、升级脚本、驱动和 CI 的用户改动。
