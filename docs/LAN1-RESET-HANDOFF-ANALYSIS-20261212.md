# SG350H 交棒前复位 lan1 失败分析（2026-12-12）

> 性质：源码对照 + 真机实测复盘。**本文不包含任何代码改动**，当前工作区已回到 `HEAD eb87dc5`。
> 结论：在 bootweb 交棒（handoff）路径上复位 lan1，在这块板上没有可行实现；保持 HEAD 原样是正确策略。

---

## 1. 结论摘要

| 问题 | 答案 |
| --- | --- |
| 交棒前能不能 `eth->halt()` | 不能。12-10 的 haltprobe 实测 state 仍为 `0x2`，r11/BMSR 四点不变，交棒后内核无输出。 |
| 能不能 assert SerDes 复位线 | 不能。assert `0x10e10070` 会清掉 Uni SerDes lane 编程，交棒路径不重跑 port scan，U-Boot 拿到空 lane。 |
| assert 后重跑 `eth->init()` 能否补救 | 不能。board-init one-shot 已置位，第二次 init 是轻量扫描（实测 65 ms，无 `mode_eth_2p5gbase_x_cfg` / `uni serdes init succeed`），不重配 lane。 |
| PHY 掉电→上电→等 link→rescan 能否补救 | 不能。实测 6 秒后 BMSR 仍 `0x7969`（bit2=0，link 未回来）；这次 lane 完好却照样静默。 |
| 只做纯 MDIO PHY 掉电（不调任何驱动） | bootweb 内 4 ms 完成、2 秒心跳全部正常、`service exited` 正常打印；**静默点后移到返回 U-Boot 之后**。 |
| 静默是"CPU 死了"还是"串口哑了" | 现有日志**无法区分**。`bw_uart_putc` 只写 DR、不回读 THRE；日志精确停在自己打印的最后一行、行完整带 `\r\n`，两种解释都成立。 |
| review 是否要求这份 bootweb 在交棒时复位 eth | 无法从 review 直接得出。review 出自 `traceless/zte133-flash`，评审对象是 **F7005 的 `zte133-openwrt`**，不是这份 SG350H bootweb；本仓库 `sy1989/sg350h-bootweb` 是独立项目（详见 §6）。实测证据只说明"交棒时复位 lan1 在这块板上做不到"。 |

**失败的本质**：交棒路径上 `board_init` 不会再跑一次，bootweb 里 `eth->init()` 又已被 board-init one-shot 降级成轻量扫描。因此**任何被 bootweb 破坏的 SerDes/PHY 活动状态都没有组件能重建**。着力点应在入口——现有的 `bw_gpy211_revive()`（热启动时把 PHY/SerDes 修回 U-Boot 期望状态）方向是对的。

---

## 2. 源码来源与版本

- 从本机 `D:/sg350h/mtd1_boot.bin` 提取到的版本串：**`U-Boot 2021.01 (Oct 14 2024)` + `SGUV2.0.0B07`**，启动日志另有 `el=3`。
- 厂商 U-Boot 源码**未开源**（第三方项目普遍靠逆向）。本文用上游 `v2021.01` 浅克隆（分析时位于 `/d/tmp/uboot-2021.01`）对照标准路径；厂商特有的行为以实测日志和二进制审计为准。
- **归属澄清**：本仓库 `git remote` 是 `https://github.com/sy1989/sg350h-bootweb.git`，这份 bootweb 是 SG350H 项目自己的代码，**不是 ZWRT 作者的**。review 出自 `traceless/zte133-flash`，评审对象是 F7005 的 `zte133-openwrt`（`REVIEW-2026-11-30.md` 头部写明基线 `2bd455ae2e`、目标机型 `zte_f7005mv3`、范围 `target/linux/zte` / `package/zte` / `package/fxfall`）。该仓库的 `bootweb/` 目录是 2026-12-06 单次提交（`5abb2c8a`）加入的 **F7005MV3 分支副本**（`vendor_ram.c` 头注释写 "F7005MV3 RAM-only path"，411/1115 行，本仓库对应文件 458/2071 行）。分析时曾下载到 `/d/tmp/zwrt-*.c` 做对照，**仅用于理解 review 出处，不构成本项目行为的依据**。

> 下文所有 `common/...`、`net/...` 行号均指上游 `v2021.01`；`adapter/...` 行号指本仓库 `HEAD eb87dc5`。

---

## 3. 交棒链路：bootm 的两次入口与静默点

### 3.1 时间线

```
bootm 0x93000000
  │
  ├─ common/bootm.c:578  iflag = bootm_disable_interrupts()
  │       └─ bootweb 全程跑在关中断环境（lwIP 靠 poll 驱动）
  │
  ├─ common/bootm.c:634  boot_fn(BOOTM_STATE_OS_PREP, ...)
  │       └─ common/bootm_os.c:25 do_bootm_standalone()
  │            └─ :38  appl(argc, argv)  → bootweb_entry() 第 1 次
  │                        ├─ adapter/vendor_ram.c:1410 bw_gpy211_revive()
  │                        ├─ adapter/entry.c:381   bw_key_monitor_stop()
  │                        │      └─ :389 "service exited: continuing boot"
  │                        └─ return 0（窗口无人进入时）
  │
  ├─ common/bootm.c:657  boot_selected_os(..., BOOTM_STATE_OS_GO, ...)
  │       └─ common/bootm_os.c:610 boot_selected_os()
  │            ├─ :613  arch_preboot_os()     ← 厂商可覆盖（上游 __weak :599）
  │            ├─ :614  board_preboot_os()    ← 厂商可覆盖（上游 __weak :605）
  │            └─ :615  boot_fn(GO) → appl() → bootweb_entry() 第 2 次
  │                        └─ adapter/entry.c:405 "duplicate entry in same bootm: skipped"
  │
  └─ 读分区 / kernel1 / ## Loading kernel from FIT Image ...
```

### 3.2 关键证据

**`do_bootm_standalone()` 忽略 `flag`**（`common/bootm_os.c:25-38`）：PREP 和 GO 两次都直接 `appl(argc, argv)`。这就是 baseline 日志里 `duplicate entry in same bootm: skipped` 的由来——本仓库 `adapter/entry.c:404-406` 用 `bw_entry_stage==2` 识别第二次入口并直接返回。

**静默点定位**：最后一次实验（只掉电 PHY + 2 秒心跳）的日志里，心跳 1–10 和 `service exited: continuing boot` 全部打印，但 `duplicate entry in same bootm: skipped` **从未出现**。所以死亡/静默发生在 `service exited` 之后、第二次 `appl()` 之前——**即 `common/bootm_os.c:613-614` 这两个厂商可覆盖的 `*_preboot_os()` 钩子所在区间**。厂商镜像闭源，无法直接确认它是否覆盖以及覆盖了什么；但这段区间正是"交棒返回 U-Boot 之后"，不在 bootweb 代码内。

**关中断窗口**：`common/bootm.c:435 bootm_disable_interrupts()` 在 LOADOS 阶段 (`common/bootm.c:578`) 关闭中断，到 `err:` 才恢复。bootweb 的 HTTP 服务全程在其中运行，靠 lwIP poll（而非中断）驱动收包。

---

## 4. `eth_init()` / `eth_halt()` 的标准语义

上游 `net/eth_legacy.c`：

```c
317: int eth_init(void)
...
331:         if (eth_current->init(eth_current, gd->bd) >= 0) {
             eth_current->state = ETH_STATE_ACTIVE;   // 只置状态
             return 0;
...
343: void eth_halt(void)
...
350:     eth_current->state = ETH_STATE_PASSIVE;       // 只置状态
```

**两者都不碰 PHY 寄存器、也不碰 SerDes 复位线**。真正的 PHY/SerDes 工作在厂商驱动的 `init` 回调里。因此：

- review 假设"`eth->halt()` 能让 GPY211C 离开活跃 SGMII/2500BASE-X"在这块板上不成立——GPY211C 是外置独立供电 PHY，MAC 侧 halt 管不到它。12-10 haltprobe 实测 state 仍 `0x2`、r11/BMSR 四点全不变。
- `eth->init()` 能否重配 lane 取决于厂商 port scan：它**只在 PHY link 状态跃变到 up 时**才写 `mode_eth_2p5gbase_x_cfg` → `uni serdes init succeed`。实测第二次 init 时 PHY 是 down（或状态未变化），于是直接跳过 lane 编程。
- `common/board_r.c:871` 的 `initr_net()`（`:626`，内部调 `eth_initialize()`）只在 `board_init_r` 执行一次。交棒后不会再有一次完整板级 init。

---

## 5. 五次真机实验逐条复盘

| # | 时间 | 镜像 sha256 前缀 | 动作 | 实测结果 |
| --- | --- | --- | --- | --- |
| 1 | 12-10 | — | `eth->halt()` | state 仍 `0x2`，r11/BMSR 不变；handback 后内核无输出 |
| 2 | 00:50 | `9519232` | handoff 处 assert `0x10e10070` bit4/5 再 release | 最后一行 `[bootweb] exit: serdes reset 0x00001333 -> 0x00001333`，之后全无输出 |
| 3 | 10:55 | `a96cbdd` | PHY 掉电 + SerDes 脉冲 + 重跑 `eth->init()` | 只有 `mac 4 link down` + `lane reprog 65 ms`，无 serdes 配置日志，停住 |
| 4 | 11:02 | `f43c1ba` | PHY 掉电→上电→等 link→rescan | `bmsr 0x7969`（bit2=0）等满 6000 ms，仍停住 |
| 5 | 11:25 | `f12a5d73` | 仅纯 MDIO PHY 掉电 + 2 s 心跳（不调 vendor 驱动） | 掉电 4 ms，10 个心跳 + `service exited` 全正常；`duplicate entry` 未出现 |

### 实验 2：assert SerDes 直接卡死

`adapter/vendor_ram.c:1357-1358` 定义 `BW_LOCAL_RESET_70 = 0x10e10070`、`BW_LOCAL_RESET_SERDES = 0x0030`。read-modify-write 清 bit4|bit5 后，Uni SerDes lane 编程被清掉。正常启动日志的顺序是：

```
revive: serdes rx+tx reset released 0x1313 -> 0x1333
gpy211 init OK! mdio:mdio1
uni serdes init succeed
mac 4 phy status changed: 2.5G full-duplex
```

`bw_gpy211_revive()`（`adapter/vendor_ram.c:1410`，尤其 `:1428-1449`）只做 release、不做 assert，所以 lane 编程保留。我们在交棒处 assert 之后没有 port scan 重编程 → U-Boot 拿到空 lane → 卡死。

### 实验 3：`eth->init()` 不重建 lane（决定性证据）

`a96cbdd` 的日志：

```
[bootweb] service exited: continuing boot
mac 4 link down
[bootweb] eth reset: bmcr 0x3040 > 0x3840 serdes 0x00001333 > 0x00001333 lane reprog 65 ms
<停住>
```

65 ms 内**没有** `mode_eth_2p5gbase_x_cfg` / `uni serdes init succeed`，只有一条 `mac 4 link down`。第二次 init 走的是"link down → 关端口"分支，不配 lane。机制：port scan 只在 link **跃变到 up** 时配 serdes；掉电让它读到 down，不掉电则"状态没变化"，两条路都不触发重编程。

### 实验 4：PHY 完整上电周期也无效

`f43c1ba` 系列日志：

```
[bootweb] eth reset: bmcr 0x3040 power-cycle, bmsr 0x7969 after 6000 ms, rescan ok, total 6367 ms
<停住>
```

BMSR bit2（link status）始终为 0，6 秒预算用满。这次**从未 assert SerDes、lane 完好**，仍然静默——说明失效不只在 lane 编程，PHY 自身也回不到 U-Boot 期望的状态。

### 实验 5：死亡点后移（最重要的新信息）

`f12a5d73` 的日志：

```
#####################[bootweb] hop: lan1 phy-down starting
[bootweb] eth reset: bmcr 0x3040 > 0x3840 phy powered down in 4 ms
[bootweb] hop: phy-down returned in 4 ms
[bootweb] hop: hb 1
...
[bootweb] hop: hb 10
[bootweb] hop: console alive 2000 ms after phy-down
[bootweb] service exited: continuing boot
<停住>
```

- 开头 21 个 `#` 是窗口提示（`adapter/entry.c:302-306`，每 500 ms 一个），正好 10 s，正常。
- PHY 掉电在 bootweb 里只花 4 ms，之后 2 秒心跳全部正常 → **掉电动作本身在 bootweb 内无害**。
- `service exited` 之后的 `duplicate entry in same bootm: skipped` 没打印 → 静默点在交棒返回 U-Boot 之后（见 §3.2）。

### "哑还是死"未能判定

`adapter/vendor_ram.c:471 bw_uart_putc()` 的实现是：

```c
*dr = (uint32_t)(unsigned char)c;      /* 只写 DR */
while (gap--) __asm__ volatile("nop");  /* ~0.3 ms 空转，从不回读 THRE/LSR */
```

所以"没有后续输出"只能证明字节没被移出，不能证明 CPU 停了。线索：`0x10e10070`（lan1 SerDes reset）和 `0x10e10044`（probe 中的 `topcrm-44`）同属 `0x10e10000` 这个 TOP CRM 时钟复位模块，UART 在 `0x10d0d000`，时钟也出自该模块。碰 lan1 的复位/时钟域时把 UART 一起带哑是合理猜测，但未验证。

曾准备了一个 A/B 镜像 `out/bootweb-sg350h-hopwait.img`（sha `bce5100f...`，`BW_HOP_NO_PHY=1`：同样 2 s 心跳、完全不碰 PHY），用于区分"lan1 被改 link down"与"交棒被推迟 2 s"；按用户决定未测试，镜像已删除。

---

## 6. review 的归属：它评审的不是这份 bootweb

用户纠正：**bootweb 不是 ZWRT 作者的**。核对结果：

- 本仓库 remote 是 `https://github.com/sy1989/sg350h-bootweb.git`，是独立的 SG350H bootweb 项目；第三方仓库 `traceless/zte133-flash` 里的 `bootweb/` 是 **2026-12-06 由 `doctor` 单次提交新增**的（`5abb2c8a` "新增350h免拆刷机，支持bootweb"），且其 `vendor_ram.c` 头注释明确写着 "F7005MV3 RAM-only path"、行数 1115（本仓库 `adapter/vendor_ram.c` 为 2071 行）。它是 F7005 那条线的副本，**不能拿它推断本项目的行为或 review 的意图**。此前本文把该文件的 `return bw_serve(&p);` 当作"作者的做法"来论证 review 第三条的对象，这个论据不成立，已撤回。
- review 原文（`docs/REVIEW-2026-11-30.md`）评审的是 **F7005 的 `zte133-openwrt`**：基线 `2bd455ae`，范围 `target/linux/zte`（55 个内核补丁、DTS、打包脚本）、`package/zte`、`package/fxfall`、CI。**评审对象里没有 bootweb 源码**。用户最初转贴的四条 review 是"看看我们的有没有相应问题"的对照请求，不是针对本仓库提交的缺陷报告。
- `BOOTWEB-P0-P2-TASKS-2026-11-30.md` 的范围才包含"同级 `bootweb/` 仓库"，但其中没有 halt/eth/SGMII/2500BASE 条目；`docs/SG350H-bootweb适配计划.md` 提到"重启 / PSCI 是否正常"只是待探测项，也没有要求交棒前复位 eth。

因此，本文 §1–§5 的所有结论都只依赖**本项目源码 + 本机实测日志**，不依赖"作者意图"的推断。关于" reboot 时 lan1 状态变化"的实测事实仍然成立：2026-12-10 测到 BMCR 冷 `0x3040` → Linux reboot 后 `0x3840`（PHY 掉电位）、`0x10e10070` 冷 `0x1333` → 热 `0x1313`。但**这描述的是 Linux reboot 后的寄存器状态，既不是 bootweb 做的，也不能推断出 bootweb 交棒前必须做什么**。

用户随后明确："我不需要 reboot 做啊，reboot 是 U-Boot 做全部复位的" —— 即 reboot 路径由 U-Boot 全量板级 init，bootweb 不插手；最终 reboot 路径保持原样。

### 关于 SG350H 的 PSCI 复位（旁支结论）

启动日志里的 `el=3` 说明 U-Boot 跑在 EL3。在 EL3 执行 `smc #0`（x0=`0x84000009`）会同步异常到 EL3 自己（EC 0x17），落到 U-Boot 向量 → "Synchronous Abort" → ZTE 的 "Resetting CPU ..." → `do_reset`。`psci_probe`(`0x8801842c`) 首条判断就是 `currentel==3 → -EINVAL`。所以现有 `bw_psci_reboot` 能复位成功只是"异常兜底"，并非 PSCI 正常服务。干净的 `reset` 路径是 `do_reset`(`0x88018404`) → `sysreset_walk_halt`(`0x880183d4`) → 唯一驱动 `zx_reboot`(`0x88051e94`)：`writel(1<<bit, base)` → `udelay(5000)` → 立刻复位。仓库里的 `bw_ub_reboot()` 因 `BW_USE_DISCOVERY` 被挡掉，且其 `BW_UB_DO_RESET 0x88018444` 是针对另一套 reloc 的测量值，不能直接照抄。**这与 lan1 复位无关，仅备查。**

---

## 7. 最终状态与遗留问题

### 7.1 代码与镜像

- `git checkout -- adapter/vendor_ram.c adapter/entry.c include/platform.h tests/test_bootweb.py`，工作区回到 `HEAD eb87dc5`，`git status --short` 为空。
- 重新打包的干净镜像 `out/bootweb-sg350h.img`，sha256 `494931495d0215e93ff80b079a583db0f1393f798f80be6015f867cf0770aab5`。与 `out/bootweb-sg350h-0.2.2.img` 代码相同，sha 差异只是内嵌构建版本串（日期）。
- 测试 `py -m unittest discover -s tests`：231 例，43F/12E/10S，与全程基线一致（既有失败源于 F7005/D840N 布局表移除）。
- 交棒路径完全不碰 lan1；reboot 路径不做 PHY 掉电，全部交给 U-Boot。

### 7.2 遗留问题（待后续，不影响当前版本）

1. **`BW_LOCAL_RESET_70` 注释与实测值矛盾**：冷 `0x1333`、热 `0x1313`，两者异或 `0x0020`，即被 assert 的是 **bit5**，而 `adapter/vendor_ram.c:1358` 的注释写 `bit4 = rx reset, bit5 = tx reset`，`bw_gpy211_revive()` 的注释（`:1422`）也写 "bit4, lan1's serdes rx reset, is left asserted"。DT 里 `local_reset` 的 specifier 4/5 到寄存器 bit 的映射可能有偏移，需确认后再改注释；当前 `BW_LOCAL_RESET_SERDES = 0x0030` 同时检查两位，逻辑不受影响。
2. **厂商 `*_preboot_os()` 是否覆盖、以及它做了什么**：这是解释"交棒后静默"的最后一环，需要厂商源码或二进制反汇编才能定论。若日后重开此课题，先用"静默后等 90 s 看 lan1 灯 / ping"判定哑与死，比继续猜代码省事。
3. **入口侧 revive 已覆盖的场景**：热启动（从 Linux reboot 进入 bootweb）时 `bw_gpy211_revive()` 会修 SerDes release + PHY 软复位；冷启动 `healthy, untouched`。这是当前唯一验证可行的 lan1 处理位置。

---

## 8. 参考：实测原始数据位置

- 逐次实验与判读记录：`.workbuddy/memory/2026-12-12.md`（00:25 – 11:45 各段）。
- 二进制审计数据：`reports/offline-2026-11-02.json`、`reports/audit.json`。
- 本仓库适配说明：`docs/ADAPTATION.md`、`docs/INSTALL-SG350H.md`、`docs/HARDWARE-TESTS-AND-ROLLBACK.md`。
