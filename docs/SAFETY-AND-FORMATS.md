# 固定布局、更新格式与安全边界

本文件描述已实现的离线策略，不授予实机刷写许可。地址区间均为左闭右开的物理 NAND 字节偏移。Flash 为 256 MiB，擦除块 128 KiB，页 2048 字节；实际驱动必须再次确认几何参数。

## 当前布局与保护

| 区域 | 偏移区间 | 大小 | bootweb 策略 |
| --- | --- | --- | --- |
| 前级 BTL | `0x00000000–0x00020000` | 128 KiB | 永远不写 |
| U-Boot 主程序窗口 | `0x00020000–0x00180000` | 1408 KiB | 仅 U-Boot 包；另需 BTL 与串口救援门槛 |
| 环境变量 | `0x00180000–0x001A0000` | 128 KiB | 永远不写 |
| boot 尾部 | `0x001A0000–0x00200000` | 384 KiB | 永远不写，包括空白字节 |
| kernel / mtd2 | `0x00200000–0x00A00000` | 8 MiB | 系统包最后写 |
| dtb / mtd3 | `0x00A00000–0x00B00000` | 1 MiB | 系统包第二个写 |
| parameter tags / mtd4 | `0x00B00000–0x00F00000` | 4 MiB | 整区永远不写 |
| root / mtd5 | `0x00F00000–0x0FF00000` | 240 MiB | 系统包首先写 |
| scratch / mtd6 | `0x0FF00000–0x10000000` | 1 MiB | 当前保留，不单独写 |

原生实测成功后才允许移除 scratch 并将 root 扩至 241 MiB；此时 root 终点为 `0x10000000`。后备路线达标后才允许 root 改为 237 MiB，并将 `[0x0FC00000,0x10000000)` 作为 4 MiB recovery。两种未来布局相互排斥，均必须保持 root 的 `mtd5` 别名与 `/dev/mtdblock5`。

以上是 D840N 的重建布局。**SG350H 两套分区表**（`sg350h` ZWRT / `sg350h-stock` 原厂）的 boot 分区是 `0x0..0x200000`：`0x0..0x180000` 是 BTL 与 `u-boot.bin`，`0x180000..0x200000` 的 512 KiB 是 env，可由 bootcmd 编辑器写入（只改一个变量），见本文件最后一节。

`0x0..0x180000` 的保护由编译期 `BW_UBOOT_WRITE_MODE` 决定，只有三个合法值：`0` 锁死 `0x0..0x180000`（**默认，仓库只产出这一档**）、`1` 只锁 BTL 擦除块 `0x0..0x20000`（`--allow-uboot-write code`）、`2` 全开（`--allow-uboot-write all`）。同一个值同时决定 `src/flash.c` 的 `protected_regions()`、`adapter/vendor_ram.c` 的写窗口和 `/api/state` 的 `can_uboot_write` / `uboot_write_mode`，不会出现「校验放行、擦除却 -1」的半解锁状态。默认构建就是设备构建，解锁参数直接加；`--unadapted` 的验证构建里没有 attach，这段代码根本不存在，`tools/build.py` 会直接报错。指纹窗口始终是 `0x0..0x20000`：`code` 档改的是它之外的 U-Boot 主体，写完门禁仍过；`all` 档写坏或改写 BTL 后本镜像会被门禁拒绝，只能 TTL 重刷。

后备完整镜像（包括 FIT 封装与 DTB）必须不超过 `0x3C0000`，即 3.75 MiB，另留两个擦除块。`check_recovery_size.py` 只检查体积，不验证它是否真能启动，更不会划分分区。

## 系统更新包

使用现有 `immortalwrt-sk-d840n-sysupgrade.bin` 格式，接受普通 USTAR/GNU regular tar 成员，不接受压缩 tar、PAX、扩展名称、链接和特殊文件。

目录前缀固定为 `sysupgrade-skyworth_sk-d840n/`，包含 `CONTROL`、`kernel`、`dtb`、`root` 四个非空文件；允许一个对应目录成员。`CONTROL` 内容固定为 `BOARD=skyworth_sk-d840n` 加 LF。未知成员、重复成员、路径穿越、非零填充、拼接 archive、截断和无完整终结块均拒绝。

检查 fwtool 元数据及其 CRC；要求板型、target、兼容版本匹配。可识别 fwtool signature chunk 的 CRC，但**没有签名真实性验证**，SHA256/CRC 不等于来源可信。只应使用用户信任的镜像。

kernel 必须是 ARM64/Linux/gzip uImage，load/entry 为 `0x80200000`，长度不超过 8 MiB，校验头 CRC、数据 CRC、声明长度及 gzip 头。也接受 FIT（`.itb`）：按 FDT magic 分流，仅校验容器结构（`/images` 下带内联 `data` 的镜像、`/configurations` 指向它的 `kernel` 引用），**不校验 hash/签名**。当前没有实现 gzip 解压后的内核语义验证。

DTB 检查根板型、唯一 fixed-partitions 表、全部分区偏移和长度、boot/tags 只读属性、mtd 别名、root 编号与当前选择的布局。分区表及祖先节点不能禁用；`/chosen/bootargs` 必须保留 JFFS2 `/dev/mtdblock5`，拒绝重复 root 和 `mtdparts=`/`ubi.mtd=` 覆盖。root 检查 JFFS2 首节点头与 Linux CRC，不声称进行了完整文件系统一致性检查。

所有成员 SHA256 和整包 SHA256 在 RAM 中计算。只能按固定顺序写入：F7005 为 `root → kernel`，D840N 为 `root → dtb → kernel`；浏览器和更新包不能指定偏移。

## U-Boot 候选包

固定为普通 tar，恰好包含：

```text
CONTROL
uboot.bin
sha256sums
```

`CONTROL` 恰好五个 LF 结尾的字段，每个字段只能出现一次：

```text
FORMAT=sk-d840n-uboot-v1
BOARD=skyworth_sk-d840n
BASE_SHA256=<当前适配基底 stage2 的 64 位小写十六进制 SHA256>
PAYLOAD_SHA256=<uboot.bin 的 SHA256>
PAYLOAD_BYTES=1441792
```

不允许 `OFFSET`、目标分区、脚本或任何附加字段。`uboot.bin` 必须恰好 `0x160000` 字节，只代表 `[0x20000,0x180000)`；2 MiB 的完整 boot.bin 会被拒绝。`sha256sums` 使用 `hash`、两个空格、成员名和 LF，恰好列出 CONTROL 与 uboot.bin。

包内基底必须匹配固化在适配构建中的基底；擦除前还会通过固定 ECC 读取实际已安装 stage2 并核对。原厂 `svn358069` 不会因为提供了 profile 就变成可写基底。安装新的 stage2 后，要重新审查对应适配基底，不能让上传包自行声明新版本可信。

除普通格式校验外，U-Boot 擦写必须通过目标平台 `verify_boot`，检查实际 BTL 装载长度、容器条件和可执行结构。当前尚无真实回调，所以不能刷 U-Boot。

## 任务与 NAND 行为

1. 一次只接收一个完整包；上传不完整或校验失败不擦除。
2. 明确确认绑定任务编号、启动期随机 token 和整包 SHA256；执行前再次检查缓冲区没有变化。
3. 擦除前校验全部目标好块容量、实际基底与保护区哈希。后一分区容量不足也必须保持零擦除。
4. 只通过已验证的厂商 ECC/坏块接口访问，不使用 raw/OOB 写入或 `run_command("nand ...")`。错误与短读都必须按失败处理。带 OOB 的备份同样只走普通页写：spare 只用来读坏块标记，从不回写（原厂 OOB 里的 ECC 是纠错前的值，写回去与数据区不自洽）。OOB 的 stride 取自当前芯片的 `mtd_info.oobsize`，不与另一载体的备份互换。坏块标记是本机 spare 的前两个字节（实测：0..1 标记、2..33 ECC、34..63 空闲），只是**旁证**；名册若把超过 1/8 的块标坏，视为 stride/极性不匹配而拒绝，避免「几乎没写」被当成成功：`nanddump --bb=padbad` 会把坏块连 spare 一起填 0xFF，名册因此为空（原厂备份工具不支持 `--bb=dumpall`，补不出真名册），真正拦住坏块的永远是芯片自己的表——两者取并集，任一说是坏块就不写。
5. 按物理分区上限跳坏块，逐页写入，并按相同好块顺序读回 SHA256。当前遇到擦写失败即停止，不自动重试或跨界寻找空间。紧凑（skipbad）恢复如果碰上分区新增坏块，镜像尾部没有槽位：写到**分区末尾**即停，绝不进入下一个分区，未写入的字节数记入 `restore.truncated`（`truncated_ff` 标明是否全为 0xFF 填充）；上传后、确认前会先统计现有坏块（`restore.bad`），超出容量时页面明确提示并由用户决定是否强行写入。
6. 写入成功或擦写过程中失败，都尝试再次核对 BTL、env、boot 尾部和 tags。失败不得显示成功；保护区读取失败也不视为保护已通过。
7. 确认请求重复提交不能启动第二次写入；确认响应断连仍继续原任务。刷新页面只查已有任务。写入期间仅服务有界的只读 HTTP 请求，拒绝重启、取消或替换任务。
   裸分区恢复的每个分片是一次独立任务（各自的编号、摘要与确认）；恢复成功后该任务可被下一片释放，
   普通刷机包仍保持「必须重启」规则。分片只擦写自己的 128 KiB 块区间，含保护区的分片在第一次擦除前拒绝。
   固件末尾不是整块时不隐式补齐：长度非 128 KiB 整数倍的镜像默认拒绝，只有请求在模式后带 `_pad`（用户已确认）才接受，
   最后一块擦除后只写文件覆盖的页，其余保持擦除态 0xFF（`restore.pad` 报告字节数），且补齐后不得超出分区末尾。
   备份/dump 不是整块的一律当截断处理，不要加 `_pad`：那会把最后一块的原有内容抹成 0xFF。
   页面上的「解锁」只是界面门闩，不改变设备策略：boot 的 BTL 与 U-Boot 代码（0x0..0x180000，BTL 占 `0x0..0x20000`）在任务校验
   与执行两层都由 `allowed()` 拒绝，解锁后能写的只是同一分区里保护块之外的部分（env）。跨分区表恢复由 URL 的 `<table>/` 前缀声明，
   服务端只接受 SG350H 的两张表，并按该表做尺寸校验、偏移换算与保护区检查。

掉电不具备事务原子性。系统包中途失败可能留下混合版本，U-Boot 更新中途掉电可能无法正常启动。写后读回成功只是本次写入完成，必须再经实际重启验证。

## SG350H：env 编辑与重建 UBI 的边界（2026-12-03）

- **env 只改一个变量**。SG350H 的 env 是 `0x180000` 起 512 KiB 单副本，CRC 覆盖整块、无 envver。`POST /api/bootcmd`（纯文本 ≤1024 B）由 `bw_env_set()` 执行：解出变量表、只替换 `bootcmd=`、其余变量逐字节保留。坏块按 U-Boot `nand_read_skip_bad` 的语义跳过——物理好块按序拼成逻辑镜像，坏块位置由后续好块前移，尾部补 0；CRC 覆盖这个紧凑后的 `0x7fffc` 字节。只擦写逻辑首块对应的物理好块（首块已坏时写到第二块），其余好块保持原样；读回也走同一前移顺序。拒绝条件：紧凑镜像 CRC 原本就不符、值超长或含换行/非可打印字符、写闸未开、没有任何好块。
- **`/api/env-repair` 对两套 SG350H 布局直接拒绝**。它是 D840N 的 128 KiB 模板修复，会覆盖这一块的头 128 KiB 并用外来变量表替换厂商变量（`ethaddr`/`mtdparts` 一起丢），剩余 384 KiB 又让整块 CRC 失效。写版固件为 bootcmd 编辑器打开了 `BW_CAP_ENV_REPAIR`，所以这条拒绝在路由层显式写死，不能只靠能力位。
- **重建 UBI 只在 ZWRT 表且写版固件下存在**。`POST /api/ubi-reset` 先回 `202 {"ubi":"accepted"}`，真正的擦写发生在回复之后的服务循环里：因此浏览器断开不影响它，同时也**没有取消**入口。跨度是 `ubiconcat0` 32 MiB + `ubiconcat1` 179 MiB（1688 个好块），跳过坏 PEB 并计数（`state.ubi_skipped`），`kernel1`、`others`、`tags`、`vid` 都不在跨度内。每个好 PEB 写 `UBI#` EC 头，卷表只落在拼接区头两个好块，回读两段头部 `UBI#` 后才算成功。重建后系统是空的，必须重启由首启 `ubimkvol` 建立 `rootfs_data`；中途掉电等于该系统暂时不可启动（可再次重建或整片恢复）。`POST /api/ubi-reset/overlay` 是它的廉价版：不重建卷表，只把 `rootfs_data` 已映射的 LEB（和 fastmap 块）擦成空闲块，rootfs 与 `kernel1` 一个字节都不写，等价 `factoryreset`，阶段 `ubi-clear` → `ubi-clear-done`/`ubi-clear-failed`，`state.ubi_cleared` 报告释放的块数；设备上没有可解析的卷表时直接失败，不会盲擦。
- **一个窗口管三条写路径**。写版固件的 adapter 窗口是 `0x180000` 以上整片（`BW_WRITE_START=BW_ENV_SG350H_OFFSET`、`BW_WRITE_END=BW_FLASH_SIZE`），自升级、裸分区恢复、bootcmd 编辑、重建 UBI 共用它；`0x0..0x180000` 的 BTL 与 `u-boot.bin` 在任何窗口之外，任何请求都擦写不到。分区级的保护区（现在只剩 `0x0..0x180000` 的 BTL + U-Boot 代码）仍由 `allowed()`/`protected_regions()` 在每次擦除前逐块检查；`0x4300000` 处的 bootweb 窗口是可写分区，服务从 RAM 运行所以擦它不会中断本次操作，代价是重启后回不到页面。
- **除 U-Boot 代码区外全部可写（2026-12-03）**。`0x0..0x180000`（BTL + u-boot.bin）是唯一保护区，任务校验和执行两层都拒绝。`others` 里的 bootweb、`tags`（parameter tags）、`vid`（GN25L95 校准）、所有系统分区都是普通可写分区：整片恢复会把它们一起改成备份里的值。代价是三项——0x4300000 被覆盖后重启跑的是备份字节，要重新刷 bootweb 才能再进页面；`tags`/`vid` 是每机数据，用别人的备份恢复就是别人的 MAC/校准；`vid` 写错光模块校准就没了（重新校准需要仪器）。页面的整片恢复确认框把这些逐条写明。
- **写 `others` 会写掉 bootweb（2026-12-03）**。bootweb 在 `others` 内 +1 MiB 起 4 MiB（`0x4300000..0x4700000`），所以拿别人机器的 `others` 备份（那 4 MiB 通常全 `0xFF`）恢复，bootweb 就没了。页面在上传前就用 `blankBytes()` 检查将要落盘的 4 MiB：全 `0xFF`/全 `0x00` 时卡片上出警告，写明「到「bootweb 与 env」页重刷 bootweb」，并可选同时把 bootcmd 恢复成系统启动命令（剪掉 `nand read … 0x4300000` 与它的 `bootm 0x93000000`，剪空则用该表默认值）。这一步只看文件、不读设备 flash，因此不构成任何额外写操作；真正的写仍是原来那一次带确认的 `others` 恢复。不勾 bootcmd 恢复时，`bootcmd` 会继续指向空的 `0x4300000`——重启前必须先重刷 bootweb。
- **整片恢复会先看 bootweb，再看分区（2026-12-03）**。整片 dump 的偏移就是 Flash 偏移，所以页面在识别文件、按钮可用之前，
 就用同一个 `blankBytes()` 读 `0x4300000..0x4700000` 这 4 MiB；空的时候写明「恢复会抹掉 bootweb、重启回不到本页」，并给出
 「同时把 bootcmd 改成系统启动命令」选项。点「恢复整片」时再扫一次（文件可能换过），确认框按结果分两种措辞。
 每张分区卡片各有一条进度行（就在它的刷写按钮下面），进度由「设备已接受的字节数」换算——页面一次只发一片，所以不需要设备端新增协议；
 进度只是显示，跨分区仍然没有事务：失败即停，已完成的不回滚。
- **页面动作不是设备事务**。解锁只改页面门闩、不下发任何设备指令；每张卡片是一次独立的「token + 上传 + 确认 + 回读」，整片写是页面侧的串行循环，任一分区失败即停止，已完成的分区保持。
- **整片备份只对原厂 14 分区表开放**。整片 dump 的字节偏移是按原厂表拍的，ZWRT 表下同一份文件会落到 `ubiconcat0`/`kernel1`/`ubiconcat1` 上，等于用别人的分区表覆盖自己的系统。页面用 `wholeVisible()`（`isSG() && 当前表 === 'stock'`）把这一段整体隐藏，ZWRT 只能逐个分区恢复或用「重建 UBI」；选中整片文件时若当前不是原厂表，页面明确提示原因而不是静默忽略。
- **bootcmd 自检只读，不改任何东西**。开机、`POST /api/bootcmd` 之后、`/api/upgrade` 完成之后各读一次变量区（64 KiB），设备端粗判值里是否同时含 `nand read 0x93000000` 与 `bootm 0x93000000`；地址、窗口、对齐和读长度由页面再解析。读不到就报 `checked=false`（未知），不会误报成"缺失"。真正写入只有一条路：「补上启动命令」→ 重新读设备当前值 → 按完整判据检查/修复链 → 确认完整文本 → `POST /api/bootcmd`（与手写走同一个接口、同一套拒绝条件）。完整判据包括目标地址、128 KiB 对齐、`bootm` 和读长度；只读到半截 `nand read` 会补成完整链，读长度按选中镜像大小（最小 `0x80000`，超出按 128 KiB 向上取整），没选文件时保留已有合法长度。新命令在前、原命令兜底：bootweb 镜像坏了仍会回到系统。

## HTTP 边界

只允许 `GET /`、`GET /recover`、`GET /api/state`、`GET /api/layouts`、`GET /api/bootcmd`，以及带 token 的 `POST /api/upload`（含 `/api/upload/stock`、`/api/upload/zwrt`、`/api/upload/zwrt/rebuild`（强制擦除重建）、`/api/upload/restore/<table>/<partition>/<mode>[/<offset>]`）、`/api/bootcmd`、`/api/ubi-reset`（`/convert` 为别名，`/overlay` 只清 overlay）、`/api/upgrade`、`/api/env-repair`、`/api/confirm`、`/api/cancel`、`/api/boot`、`/api/reboot`。无 shell、任意内存写、Flash 偏移或文件路径接口。

单头部上限 4096 字节，最多 32 个头；拒绝 chunked、Expect、重复 Content-Length、异常换行、折叠头和 GET body。设备端 Host 必须为 `192.168.1.2[:80]`（默认值，可用 `--ip` 修改），Origin 如存在也必须匹配；不启用 CORS，返回 no-store 与限制性 CSP。

token 必须来自设备熵源，不可用公开 MAC 或启动时间代替。当前设备熵源也尚未适配。网络端为无 TLS 的隔离直连恢复网段，不面向 WAN。
