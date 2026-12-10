/* SPDX-License-Identifier: GPL-2.0-only
 * Minimal, gate-locked vendor attach: runtime-discovered read path plus the
 * measured write entries. This file is compiled only when the build passes
 * --vendor-ram (BW_VENDOR_RAM_ENABLE=1), which is the one device build:
 * tools/build.py always adds BW_VENDOR_WRITE_ENABLE=1 with it, because a
 * read-only recovery image cannot do anything a recovery image is for.
 *
 * There is no read-only flavour. What keeps a bad write out is policy, not a
 * missing symbol:
 *   - protected_regions() in src/flash.c (BTL/U-Boot window by write mode,
 *     bootweb's own window, stage2/recovery)
 *   - the write floor and the per-layout write window checked on every call
 *   - the runtime fingerprint gate before any callback is published
 * Writing without --vendor-ram leaves adapter/vendor_unverified.c linked,
 * which returns -1 unconditionally.
 *
 * With BW_VENDOR_WRITE_ENABLE=1 the measured entries are installed for
 * kernel+dtb only (SG350H: the discovered mtd, gated by its own windows):
 *   erase      -> mtd_erase(mtd, erase_info{addr=block,len=0x20000})
 *   write_page -> mtd_write(mtd, offset, 0x800, &retlen, page)
 *   reboot     -> do_reset(NULL,0,0,NULL)
 * Root, env/boot header, parameter tags, the stage2 window and native/recovery
 * layouts remain locked (BW_CAP_ROOT_WRITE and those layout bits stay 0), and
 * the write path requires the exact measured reloc offset 0x17F3C000.
 *
 * NAND read and Ethernet reuse the resident U-Boot 2021.01-svn308776 ABI
 * measured on 2026-11-04 (docs/spec-bootweb-ram-20261103/spec.md P4.1):
 *   reloc_off = gd+0x98, relocaddr = gd+0x70, runtime = link + reloc_off
 *   eth_current = 0x880B1938 (struct at 0x28/0x30/0x38/0x40/0x48)
 *   RX hook slot = 0x880AD520 (patched for one recv() call, then restored)
 *   nand_info[0] = 0x880AC580, nand_read_skip_bad = 0x8801CE94,
 *   mtd_block_isbad = 0x880192C0 (D840N; SG350H is 0x880192EC, see BW_UB_BLOCK_ISBAD)
 * Write/reset ABI measured in docs/spec-bootweb-p7-20261104/spec.md §2.2.
 * Only RAM-resident state is touched. Never implement any of this through
 * run_command("nand ...") or scripts. */
#include "platform.h"
#include "net_bridge.h"

#ifndef BW_VENDOR_RAM_ENABLE
#define BW_VENDOR_RAM_ENABLE 0
#endif
#ifndef BW_VENDOR_WRITE_ENABLE
#define BW_VENDOR_WRITE_ENABLE 0
#endif
/* SG350H vendor boot region policy; src/internal.h carries the full rationale
 * and tools/build.py --allow-uboot-write [code|all] the only way to change it.
 * Repeated here because this file does not include internal.h. */
#ifndef BW_UBOOT_WRITE_MODE
#define BW_UBOOT_WRITE_MODE 0
#endif
#if BW_UBOOT_WRITE_MODE < 0 || BW_UBOOT_WRITE_MODE > 2
#error "BW_UBOOT_WRITE_MODE must be 0 (locked), 1 (U-Boot code) or 2 (all)"
#endif
/* F7005 single-block write self-test: enables the self-discovered erase and
 * _write_oob path for one erased block in the stock parameter-tags span. Only
 * ever compiled together with the F7005 RAM build. */
#ifndef BW_F7005_WRITE_TEST
#define BW_F7005_WRITE_TEST 0
#endif
/* Verbose bring-up trace: per-frame RX dumps, recv()/hook addresses, the
 * eth init state and the raw MTD field dump. Kept for validating a new U-Boot
 * build; off so a normal boot stays quiet. Set to 1 to re-enable. */
#ifndef BW_VENDOR_DEBUG
#define BW_VENDOR_DEBUG 0
#endif
#if BW_F7005_WRITE_TEST && (!BW_PLATFORM_F7005 || !BW_VENDOR_RAM_ENABLE)
#error "BW_F7005_WRITE_TEST requires BW_PLATFORM_F7005 and BW_VENDOR_RAM_ENABLE"
#endif
/* Layout 4 (F7005MV3) has no vendor stage2 window: secure boot owns everything
 * below 0x280000, so the installed-code fingerprint is the first read-only
 * erase block and every writable window moves to the rebuilt table. */
#ifndef BW_PLATFORM_F7005
#define BW_PLATFORM_F7005 0
#endif
#ifndef BW_PLATFORM_SG350H
#define BW_PLATFORM_SG350H 0
#endif
#if (BW_PLATFORM_F7005) + (BW_PLATFORM_SG350H) > 1
#error "pick exactly one platform"
#endif
/* How long the SG350H port re-scan may keep re-running the vendor port scan
 * while it waits for a link (see bw_eth_poll_frames). It has to outlast the
 * boot window plus its link-wait allowance, otherwise the window can still be
 * open while nothing is re-enabling the port any more. */
#ifndef BW_PORTSCAN_MS
#define BW_PORTSCAN_MS (BW_BOOT_WINDOW_MS + BW_LINK_WAIT_MS + 5000u)
#endif
/* How long entry may wait for lan1's copper link before running the vendor
 * port init (see bw_gpy211_revive). This is NOT the entry window: it runs
 * before the window is armed, so a slow link only delays bootweb, it never
 * eats into the time the operator has to press Reset or open the page. */
#ifndef BW_COPPER_WAIT_MS
#define BW_COPPER_WAIT_MS 20000u
#endif
/* F7005MV3 and SG350H share the runtime-discovery attach. The SG350H vendor
 * U-Boot (2021.01, 2024-10-14) is unencrypted so static addresses are
 * theoretically recoverable, but none of the eth_current/nand_info/RX-hook
 * slots have been measured offline yet; until they are, the attach uses the
 * same DRAM discovery validated on F7005MV3 hardware (same 2021.01 vendor
 * family, same link base 0x88000000, same BW_UB_IMAGE_MAGIC). Measured static
 * addresses can replace the discovery later without changing the service. */
#if BW_PLATFORM_F7005 || BW_PLATFORM_SG350H
#define BW_USE_DISCOVERY 1
#else
#define BW_USE_DISCOVERY 0
#endif
/* Layout 4 (F7005MV3) has no vendor stage2 window: secure boot owns everything
 * below 0x280000, so the installed-code fingerprint is the first read-only
 * erase block and every writable window moves to the rebuilt table. */
#if BW_PLATFORM_F7005
#define BW_PROBE_START 0x0u
#define BW_PROBE_SIZE  0x20000u
#define BW_PROBE_BASE  BW_BASE_F7005
#elif BW_PLATFORM_SG350H
/* The SG350H fingerprint is the BTL block 0x0..0x20000 (measured on the
 * reference unit, BW_BASE_SG350H). It is identical under the vendor firmware
 * and under ZWRT: neither ever writes the boot partition, so one image serves
 * both states and a firmware switch cannot bypass the gate. */
#define BW_PROBE_START 0x0u
#define BW_PROBE_SIZE  0x20000u
#define BW_PROBE_BASE  BW_BASE_SG350H
#else
#define BW_PROBE_START BW_STAGE2_START
#define BW_PROBE_SIZE  BW_STAGE2_SIZE
#define BW_PROBE_BASE  BW_BASE
#endif
#if BW_VENDOR_WRITE_ENABLE && !BW_VENDOR_RAM_ENABLE
#error "BW_VENDOR_WRITE_ENABLE requires BW_VENDOR_RAM_ENABLE"
#endif

#if BW_VENDOR_RAM_ENABLE
/* ZTE variant UART, same map as zx133-build/scripts/p3-marker/marker.S:
 * DR = 0x04, FR = 0x14 (NOT the standard PL011 0x00/0x18). */
#define BW_UART_BASE 0x10d0d000u
#define BW_UART_DR   0x04u

/* Link base differs per build: D840N (community 2021.01-svn308776) relocates
 * from 0x88000000, while the F7005 vendor U-Boot 2021.01 (2024-05-16) reports
 * relocaddr=0x9F6A7000 with reloc off=0x1D6A7000, i.e. link base 0x82000000. */
#if BW_PLATFORM_F7005
#define BW_UB_LINK_BASE   0x82000000ull
/* recv() loads the vendor RX hook from a fixed image-relative slot. Measured
 * 2026-11-17 on 2021.01 (2024-05-16): two RX paths do
 *   adrp x0,<page>; ldr x3,[x0,#0xe0]; cbnz x3; ...; blr x3
 * with the slot at recv_runtime + 0x9F30C (0x9f76b0e0 when recv=0x9f6cbdd4). */
#define BW_ETH_HOOK_FROM_RECV 0x9F30Cu
#else
#define BW_UB_LINK_BASE   0x88000000ull
#endif
#define BW_UB_ETH_CURRENT 0x880B1938ull
#define BW_UB_ETH_RX_HOOK 0x880AD520ull
#define BW_UB_NAND_INFO0  0x880AC580ull
#define BW_UB_NAND_READ   0x8801CE94ull
/* int mtd_block_isbad(struct mtd_info *, loff_t). The entry differs between the
 * two vendor U-Boots even though the ABI shape is identical, so it has to be
 * per platform -- a single constant silently breaks the other board.
 *   D840N (2021.01-svn308776): 0x880192C0, measured 2026-11-04.
 *   SG350H (boot.bin dumped 2026-11): 0x880192EC -- re-measured from
 *   mtd1_boot.bin, where it does `tbnz x1,#63` / size compare (both ->
 *   -EINVAL), `ldr x2,[x0,#0x100]` (mtd->_block_isbad), `cbz` -> return 0,
 *   else `br x2`. At the D840N value this image lands 0x2C into the *previous*
 *   function's epilogue (`ldp x29,x30,[sp],#0x20; ret`), i.e. it pops a frame
 *   that was never pushed and returns a stale w20. */
#if BW_PLATFORM_SG350H
#define BW_UB_BLOCK_ISBAD 0x880192ECull
#else
#define BW_UB_BLOCK_ISBAD 0x880192C0ull
#endif
/* P7.1 measured write/reset entries (link addresses; runtime = +reloc). */
#define BW_UB_MTD_ERASE   0x88018CC0ull
#define BW_UB_MTD_WRITE   0x88018DFCull
#define BW_UB_DO_RESET    0x88018444ull
/* Write callbacks are only valid for this exact measured image placement. */
#define BW_UB_WRITE_DELTA 0x17F3C000ull
#define BW_MTD_WRITEABLE  0x0400u
/* First two instructions at file offset 0x20000 of the verified boot.bin. */
#define BW_UB_IMAGE_MAGIC 0xd503201f1400000aull
/* gd field offsets, cross-checked against bdinfo on the same boot. */
#define BW_GD_RELOCADDR 0x70u
#define BW_GD_RELOC_OFF 0x98u

#define BW_ETH_DEV_STATE 0x28u
#define BW_ETH_DEV_INIT  0x30u
#define BW_ETH_DEV_SEND  0x38u
#define BW_ETH_DEV_RECV  0x40u
#define BW_ETH_DEV_HALT  0x48u
#define BW_ETH_DEV_MAC   0x14u

#define BW_MAX_FRAME 1536u
/* The buffer starts at 0x93000000 inside the free RAM window. F7005 keeps 120
 * MiB (package + generated UBI). SG350H gets 144 MiB: a whole 256 MiB dump
 * WITH 128-byte spare is 270.41 MiB on the wire, so 144 MiB makes it exactly
 * two requests. One request would need 270.41 MiB -- past the 0xA0000000 DRAM
 * top from 0x93000000, so it is not possible. D840N keeps its measured 24 MiB.
 * Use #if, NOT #ifdef -- the platform macros are defined to 0 when absent, so
 * #ifdef would make every build take the F7005 branch. */
#if BW_PLATFORM_F7005
#define BW_UPLOAD_BYTES (120u * 1024u * 1024u)
#elif BW_PLATFORM_SG350H
#define BW_UPLOAD_BYTES (144u * 1024u * 1024u)
#else
#define BW_UPLOAD_BYTES (24u * 1024u * 1024u)
#endif

struct bw_ub_eth_dev {
    char name[16];                                    /* 0x00 */
    uint32_t reserved_10;                             /* 0x10 */
    uint8_t mac[6];                                   /* 0x14 */
    uint8_t reserved_1a[0x28 - 0x1a];                 /* 0x1a */
    int32_t state;                                    /* 0x28 */
    int32_t reserved_2c;                              /* 0x2c */
    int (*init)(void *dev, void *bd);                 /* 0x30 */
    int (*send)(void *dev, void *packet, int length); /* 0x38 */
    int (*recv)(void *dev);                           /* 0x40 */
    void (*halt)(void *dev);                          /* 0x48 */
};
_Static_assert(__builtin_offsetof(struct bw_ub_eth_dev, mac) == BW_ETH_DEV_MAC, "eth mac offset");
_Static_assert(__builtin_offsetof(struct bw_ub_eth_dev, state) == BW_ETH_DEV_STATE, "eth state offset");
_Static_assert(__builtin_offsetof(struct bw_ub_eth_dev, init) == BW_ETH_DEV_INIT, "eth init offset");
_Static_assert(__builtin_offsetof(struct bw_ub_eth_dev, send) == BW_ETH_DEV_SEND, "eth send offset");
_Static_assert(__builtin_offsetof(struct bw_ub_eth_dev, recv) == BW_ETH_DEV_RECV, "eth recv offset");
_Static_assert(__builtin_offsetof(struct bw_ub_eth_dev, halt) == BW_ETH_DEV_HALT, "eth halt offset");

struct bw_ub_mtd {
    uint32_t type;          /* 0x00 */
    uint32_t flags;         /* 0x04 */
    uint64_t size;          /* 0x08 */
    uint32_t erasesize;     /* 0x10 */
    uint32_t writesize;     /* 0x14 */
    uint32_t writebufsize;  /* 0x18 */
    uint32_t oobsize;       /* 0x1c */
    uint8_t reserved_20[0x38 - 0x20];
    char *name;             /* 0x38 */
};
_Static_assert(__builtin_offsetof(struct bw_ub_mtd, flags) == 0x04, "mtd flags offset");
_Static_assert(__builtin_offsetof(struct bw_ub_mtd, size) == 0x08, "mtd size offset");
_Static_assert(__builtin_offsetof(struct bw_ub_mtd, erasesize) == 0x10, "mtd erasesize offset");
_Static_assert(__builtin_offsetof(struct bw_ub_mtd, writesize) == 0x14, "mtd writesize offset");
_Static_assert(__builtin_offsetof(struct bw_ub_mtd, name) == 0x38, "mtd name offset");

/* Both carriers this board ships with: SPI-NAND ("spi-nand0", 128 B OOB with
 * on-die ECC) and parallel NAND ("nand0", 64 B OOB, some parts 128 B). Shared
 * by the discovery and the measured-symbol path, so they stay outside the
 * BW_USE_DISCOVERY block. */
#define BW_MTD_NAME_SPI "spi-nand0"
#define BW_MTD_NAME_RAW "nand0"
#define BW_MTD_OOB_SPI   0x80u
#define BW_MTD_OOB_RAW   0x40u

typedef int (*bw_nand_read_fn)(void *mtd, uint64_t offset, size_t *length,
                               size_t *length_read, size_t maxsize, uint8_t *buffer);
typedef int (*bw_block_isbad_fn)(void *mtd, uint64_t offset);
#if BW_VENDOR_WRITE_ENABLE || BW_F7005_WRITE_TEST
struct bw_ub_erase_info {
    struct bw_ub_mtd *mtd;  /* 0x00 */
    uint64_t addr;          /* 0x08 */
    uint64_t len;           /* 0x10 */
    uint64_t fail_addr;     /* 0x18 */
    uint64_t time;          /* 0x20 */
    uint64_t retries;       /* 0x28 */
    uint32_t dev;           /* 0x30 */
    uint32_t cell;          /* 0x34 */
    void (*callback)(struct bw_ub_erase_info *); /* 0x38 */
    uint64_t priv;          /* 0x40 */
    uint8_t state;          /* 0x48 */
    uint8_t pad_49[7];
    void *next;             /* 0x50 */
    int scrub;              /* 0x58 */
    uint8_t pad_5c[4];
};
_Static_assert(__builtin_offsetof(struct bw_ub_erase_info, mtd) == 0x00, "erase_info mtd");
_Static_assert(__builtin_offsetof(struct bw_ub_erase_info, addr) == 0x08, "erase_info addr");
_Static_assert(__builtin_offsetof(struct bw_ub_erase_info, len) == 0x10, "erase_info len");
_Static_assert(__builtin_offsetof(struct bw_ub_erase_info, state) == 0x48, "erase_info state");
_Static_assert(__builtin_offsetof(struct bw_ub_erase_info, next) == 0x50, "erase_info next");
typedef int (*bw_mtd_erase_fn)(void *mtd, struct bw_ub_erase_info *instr);
typedef int (*bw_mtd_write_fn)(void *mtd, uint64_t to, size_t len,
                               size_t *retlen, const uint8_t *buffer);
typedef void (*bw_do_reset_fn)(void *cmdtp, int flag, int argc,
                               char *const argv[]);
/* kernel (16 MiB @0x300000) and dtb (1 MiB @0x1300000) of the rebuilt
 * d840n-ubi table, plus the whole 236 MiB ubi partition starting at
 * 0x1400000. The boot header, stage2 window, bootweb partition and the env at
 * 0x180000 stay outside every erase/write span even if a caller passes a
 * validated-looking range; env repair uses the separate 0x180000 window below,
 * gated by BW_CAP_ENV_REPAIR. */
#if BW_PLATFORM_F7005
/* kernel (16 MiB @0x700000) and the whole 233 MiB ubi partition starting at
 * 0x1700000 (there is no factory partition any more). Everything below
 * 0x700000 -- including the stock 2 MiB "others" window at 0x300000 (factory
 * BootImageNum in its first 4 KiB, bootweb in its last 256 KiB) and the stock
 * "parameter tags" window at 0x500000 -- is outside every write span. There is
 * no env window: the F7005 env at 0x280000 needs its own template and is never
 * repaired. */
#define BW_WRITE_START 0x700000u
#define BW_WRITE_END   0x1700000u
#define BW_ROOT_START  0x1700000u
#define BW_ROOT_END    0x10000000u
#define BW_ENV_START   0u
#define BW_ENV_END     0u
#elif BW_PLATFORM_SG350H
/* SG350H: every partition above the vendor U-Boot code is writable, one at a
 * time -- the 512 KiB env at 0x180000 (bootcmd editor), ubiconcat0, kernel1,
 * others, tags, ubiconcat1 and vid. They are not one contiguous run (kernel1
 * sits between the two UBI halves, and the running bootweb window lives inside
 * "others"), so the backstop here is the single rule "nothing below the start
 * of the vendor boot region the build unlocked": by default that means nothing
 * below 0x180000, because 0x0..0x180000 carries the BTL and u-boot.bin, the
 * only on-flash writer this board has, and losing it needs the TTL recovery
 * procedure. BW_UBOOT_WRITE_MODE moves that floor down for opt-in builds.
 * Per-partition protection -- the bootweb slot 0x4300000..0x4700000 is an
 * ordinary writable span now, because the service runs from RAM and can
 * rewrite its own flash copy -- lives in protected_regions() in src/flash.c
 * and is re-checked before every erase.
 * The erase/page-write entries come from the discovered mtd_info (validated by
 * the BTL fingerprint gate through the read path); bw_execute() still refuses
 * both SG350H layouts outright, so the package writer cannot reach any of
 * this. The FIRST bootweb install still goes through the resident U-Boot
 * console (docs/INSTALL-SG350H.md).
 *
 * This coarse window is a backstop, not the policy: it has to agree with
 * BW_UBOOT_WRITE_MODE, otherwise an unlocked build passes the validator and
 * then fails every erase with -1. */
#if BW_UBOOT_WRITE_MODE == 2
#define BW_WRITE_START 0u
#elif BW_UBOOT_WRITE_MODE == 1
#define BW_WRITE_START BW_SG350H_BTL_SIZE
#else
#define BW_WRITE_START BW_ENV_SG350H_OFFSET
#endif
#define BW_WRITE_END   BW_FLASH_SIZE
/* No single root: concat(ubiconcat0, ubiconcat1) is restored per partition,
 * and both halves already sit inside the window above. */
#define BW_ROOT_START  0u
#define BW_ROOT_END    0u
/* The env block itself, spelled out so bw_env_set() and the overlay clear are
 * bounded even if the coarse window above is ever narrowed again. */
#define BW_ENV_START   BW_ENV_SG350H_OFFSET
#define BW_ENV_END     (BW_ENV_SG350H_OFFSET + BW_ENV_SG350H_SIZE)
#else
/* Rebuilt d840n-ubi table: kernel 16 MiB @0x300000, dtb 1 MiB @0x1300000,
 * ubi 236 MiB @0x1400000. The write window is one contiguous run from the
 * bootweb partition start to the ubi boundary; the validator's protected
 * regions (0..0x300000 for layout 0) keep boot/bootweb untouched, and this
 * window is only the adapter-level backstop. */
#define BW_WRITE_START 0x200000u
#define BW_WRITE_END   0x1400000u
#define BW_ROOT_START  0x1400000u
#define BW_ROOT_END    0x10000000u
#define BW_ENV_START   0x180000u
#define BW_ENV_END     0x1a0000u
#endif
#endif

static void bw_copy_bytes(void *dst, const void *src, size_t n) {
    unsigned char *d = dst;
    const unsigned char *s = src;
    while (n--) *d++ = *s++;
}
#if BW_VENDOR_WRITE_ENABLE && !BW_USE_DISCOVERY
static void bw_zero_bytes(void *dst, size_t n) {
    unsigned char *d = dst;
    while (n--) *d++ = 0;
}
#endif
static int bw_same_text(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static uintptr_t bw_ub_delta;
static struct bw_ub_mtd *bw_mtd;
static struct bw_ub_eth_dev *bw_eth;
static uint8_t bw_mac[6];
static struct {
    void (*receive)(void *, const void *, size_t);
    void *context;
} bw_rx;
/* Set by bw_rx_hook_c() the first time U-Boot's recv() hands us a frame. This
 * is the only signal that proves the whole lan1 path (GPY211C -> Uni SerDes ->
 * XPCS -> XMAC0 -> NPU) is alive, and it covers the port the operator really
 * plugs into: bw_eth_ports_enabled() only reads the four GE ports (lan2..lan4),
 * never XMAC0. Two consumers: the SG350H re-scan loop (stop rescanning once
 * frames flow) and the boot window (do not let the deadline expire while
 * nothing can arrive yet). */
static volatile int bw_rx_seen;
static struct bw_ethernet bw_eth_ops;
static uint32_t bw_random_state = 0x840d1f00u;

/* This zig 0.14.1 build silently ignores -ffixed-x18, so our own code may use
 * x18 as a scratch register, while every resident U-Boot function dereferences
 * x18 as gd. x18 is therefore restored inside an assembly trampoline as the
 * last action before entering U-Boot, and saved/restored across callbacks that
 * U-Boot makes into this image. Measured: eth_init at 0x88067E08 does
 * "ldr x1, [x18]" to fetch gd->bd before calling dev->init. */
static uintptr_t bw_gd_ptr;

__asm__(
".text\n"
".balign 4\n"
".global bw_ub_call\n"
".type bw_ub_call, %function\n"
"bw_ub_call:\n"
"    stp x29, x30, [sp, #-0x30]!\n"
"    mov x29, sp\n"
"    stp x19, x20, [sp, #0x10]\n"
"    stp x21, x22, [sp, #0x20]\n"
"    mov x19, x7\n"
"    mov x20, x0\n"
"    mov x0, x1\n"
"    mov x1, x2\n"
"    mov x2, x3\n"
"    mov x3, x4\n"
"    mov x4, x5\n"
"    mov x5, x6\n"
"    ldr x18, [x19]\n"
"    blr x20\n"
"    ldp x19, x20, [sp, #0x10]\n"
"    ldp x21, x22, [sp, #0x20]\n"
"    ldp x29, x30, [sp], #0x30\n"
"    ret\n"
".size bw_ub_call, . - bw_ub_call\n");
int bw_ub_call(uintptr_t fn, uintptr_t a0, uintptr_t a1, uintptr_t a2,
               uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t *gd);

/* F7005 reset: PSCI SYSTEM_RESET (0x84000009) through the EL3 monitor.  The
 * ZX279133 DTS declares `psci { method = "smc" }`, and the F7005 vendor image
 * is secure-boot encrypted with no recoverable symbol for do_reset, so the
 * old guessed link address silently returned.  x18 carries U-Boot's gd and is
 * saved because zig ignores -ffixed-x18. */
__asm__(
".text\n"
".balign 4\n"
".global bw_psci_system_reset\n"
".type bw_psci_system_reset, %function\n"
"bw_psci_system_reset:\n"
"    stp x29, x30, [sp, #-0x20]!\n"
"    mov x29, sp\n"
"    str x18, [sp, #0x10]\n"
"    movz x0, #0x0009\n"
"    movk x0, #0x8400, lsl #16\n"
/* .inst, not the mnemonic: the freestanding target's assembler rejects `smc`
 * unless an EL3 subtarget feature is set.  0xd4000003 is `smc #0`. */
"    .inst 0xd4000003\n"
"    ldr x18, [sp, #0x10]\n"
"    ldp x29, x30, [sp], #0x20\n"
"    ret\n"
".size bw_psci_system_reset, . - bw_psci_system_reset\n");
void bw_psci_system_reset(void);

__asm__(
".text\n"
".balign 4\n"
".global bw_rx_hook_entry\n"
".type bw_rx_hook_entry, %function\n"
"bw_rx_hook_entry:\n"
"    stp x29, x30, [sp, #-0x20]!\n"
"    mov x29, sp\n"
"    str x18, [sp, #0x10]\n"
"    bl bw_rx_hook_c\n"
"    ldr x18, [sp, #0x10]\n"
"    ldp x29, x30, [sp], #0x20\n"
"    ret\n"
".size bw_rx_hook_entry, . - bw_rx_hook_entry\n");
void bw_rx_hook_entry(void *address, int length);
void bw_rx_hook_c(void *address, int length);

static unsigned char bw_scratch[BW_ERASE_SIZE] __attribute__((aligned(64)));
static unsigned char bw_upload[BW_UPLOAD_BYTES] __attribute__((aligned(64)));

static void bw_uart_putc(char c) {
    volatile uint32_t *dr = (volatile uint32_t *)(BW_UART_BASE + BW_UART_DR);
    uint32_t gap = 200000u; /* ~0.3 ms: 16-deep FIFO never fills */
    *dr = (uint32_t)(unsigned char)c;
    while (gap--) __asm__ volatile("nop");
}
/* Mirror the serial log into a small RAM ring so the self-test page can show
 * the boot-time gd/relocaddr lines without a TTL cable. Only tail bytes are
 * kept: a fresh bring-up is what matters, not the entire history. */
#define BW_SERIAL_LOG_CAP 3072u
static char bw_serial_log[BW_SERIAL_LOG_CAP];
static unsigned bw_serial_log_len, bw_serial_log_pos;
static void bw_log_store(char c) {
    bw_serial_log[bw_serial_log_pos] = c;
    bw_serial_log_pos = (bw_serial_log_pos + 1u) % BW_SERIAL_LOG_CAP;
    if (bw_serial_log_len < BW_SERIAL_LOG_CAP) bw_serial_log_len++;
}
static size_t bw_serial_log_snapshot(char *dst, size_t cap) {
    unsigned n = bw_serial_log_len, i;
    if (!dst || cap < 2u) return 0;
    if (n > cap - 1u) n = (unsigned)(cap - 1u);
    for (i = 0; i < n; i++) {
        unsigned at = (bw_serial_log_pos + BW_SERIAL_LOG_CAP - bw_serial_log_len + i) % BW_SERIAL_LOG_CAP;
        dst[i] = bw_serial_log[at];
    }
    dst[n] = 0;
    return n;
}
static void bw_log_text(const char *s) { while (*s) { bw_log_store(*s); bw_uart_putc(*s++); } }
static void bw_log_hex(uint64_t v, unsigned digits) {
    char buf[17];
    unsigned i;
    if (digits > 16) digits = 16;
    for (i = 0; i < digits; i++) buf[i] = "0123456789abcdef"[(v >> (4u * (digits - 1u - i))) & 15u];
    buf[digits] = 0;
    bw_log_text(buf);
}

static uint64_t bw_counter_frequency(void) {
    static uint64_t cached;
    if (!cached) {
        uint64_t v;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
        if (!v) v = 1;
        cached = v;
    }
    return cached;
}
static uint64_t bw_cntvct(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
}
static uint64_t bw_milliseconds(void *context) {
    uint64_t per_ms;
    (void)context;
    /* Divide first: cntvct_el0 * 1000 would overflow a 64-bit counter. */
    per_ms = bw_counter_frequency() / 1000u;
    if (!per_ms) per_ms = 1;
    return bw_cntvct() / per_ms;
}
/* Busy-wait on the virtual counter. U-Boot is single threaded and the caller
 * has nothing to yield to, so this is a plain spin. Only the SG350H port
 * re-scan needs it today, so the non-SG350H build must not warn about it. */
static void bw_spin_ms(uint32_t ms) __attribute__((unused));
static void bw_spin_ms(uint32_t ms) {
    uint64_t per_ms = bw_counter_frequency() / 1000u, t0;
    if (!per_ms) per_ms = 1;
    t0 = bw_cntvct();
    while (bw_cntvct() - t0 < per_ms * (uint64_t)ms) { }
}

/* ---- resident U-Boot ABI: validate before using any measured address ---- */
/* Captured by bootweb_entry (adapter/entry.c) before any compiled body in this
 * image could repurpose x18. */
extern uintptr_t bw_entry_x18;
#if !BW_USE_DISCOVERY
static void *bw_ub_addr(uintptr_t link) { return (void *)(link + bw_ub_delta); }
#endif
static int bw_ptr_in_uboot(uintptr_t p) {
    uintptr_t start = BW_UB_LINK_BASE + bw_ub_delta;
    return p >= start && p < start + 0x400000u;
}
static int bw_ub_init(void) {
    uintptr_t gd;
    uint64_t off, addr, magic = 0;
    /* Captured by bootweb_entry before any compiled body could reuse x18. */
    gd = bw_entry_x18;
    bw_log_text("[bootweb] uboot gd=0x");
    bw_log_hex(gd, 16);
    bw_log_text("\r\n");
    if (gd < 0x9E000000ull || gd >= 0xA0000000ull) return -1;
    off = *(volatile uint64_t *)(gd + BW_GD_RELOC_OFF);
    addr = *(volatile uint64_t *)(gd + BW_GD_RELOCADDR);
    bw_log_text("[bootweb] uboot reloc off=0x");
    bw_log_hex(off, 16);
    bw_log_text(" relocaddr=0x");
    bw_log_hex(addr, 16);
    bw_log_text("\r\n");
    if (addr >= 0x9E000000ull && addr < 0xA0000000ull) {
        bw_log_text("[bootweb] uboot word@relocaddr=0x");
        bw_log_hex(*(volatile uint64_t *)addr, 16);
        bw_log_text("\r\n");
    }
    if (off == 0 || (off & 0xFFFu)) return -1;
    if (addr != BW_UB_LINK_BASE + off) return -1;
    if (addr < 0x9E000000ull || addr >= 0xA0000000ull) return -1;
    magic = *(volatile uint64_t *)(BW_UB_LINK_BASE + off);
#if BW_PLATFORM_F7005
    /* The vendor image is a different, secure-boot build: its first two
     * instructions are not BW_UB_IMAGE_MAGIC, so only require a live code
     * stream (not an erased/zero page). The gd/off/addr consistency checks
     * above remain the real gate. */
    if (magic == 0 || magic == 0xffffffffffffffffull) {
#else
    if (magic != BW_UB_IMAGE_MAGIC) {
#endif
        bw_log_text("[bootweb] uboot image magic=0x");
        bw_log_hex(magic, 16);
        bw_log_text("\r\n");
        return -1;
    }
    bw_ub_delta = (uintptr_t)off;
    bw_gd_ptr = gd;
    return 0;
}

#if BW_USE_DISCOVERY
/* ---- runtime discovery for the vendor U-Boot (F7005MV3, SG350H) ----
 * No measured static symbol table is available for these vendor builds, so locate
 * the live struct mtd_info that nand_init() left in DRAM. Two independent
 * read-only probes: (a) find the "spi-nand0" string, then the qwords that
 * point at it (the mtd_info name field); (b) fingerprint size/erasesize/
 * writesize/oobsize. Nothing here calls into U-Boot; it only dumps. */
#define BW_SCAN_START   0x9E000000ull
#define BW_SCAN_END     0xA0000000ull
/* ZTE ships two NAND types on this board family and both are expected in the
 * field: SPI-NAND (spinand, mtd name "spi-nand0", 128 B OOB carrying on-die
 * ECC) and parallel NAND (nand_base, mtd name "nand0", 64 B OOB; a few 2 Gbit
 * parts use 128 B). Every part seen so far is 2 KiB page / 128 KiB erase, which
 * is what the compiled BW_PAGE_SIZE/BW_ERASE_SIZE, the uImage layout and the
 * UBI PEB size assume -- so only the OOB size and the mtd name differ, and the
 * same image drives both. A part that changes page or erase size would break
 * the image format itself, so it is reported and refused instead of guessed. */
#define BW_MTD_NAME_LEN 10u
#define BW_DUMP_BYTES   0x100u
#define BW_DISCOVER_MAX 4u

static uintptr_t bw_find_text(uintptr_t start, uintptr_t end, const char *text) {
    uintptr_t p;
    for (p = start; p + BW_MTD_NAME_LEN < end; p++) {
        if (*(volatile unsigned char *)p != (unsigned char)text[0]) continue;
        if (bw_same_text((const char *)p, text)) return p;
    }
    return 0;
}
#if BW_VENDOR_DEBUG
static char *bw_hex_put(char *o, uint64_t v, unsigned digits) {
    unsigned i;
    for (i = 0; i < digits; i++) *o++ = "0123456789abcdef"[(v >> (4u * (digits - 1u - i))) & 15u];
    return o;
}
#endif
/* Sixteen 0x20-byte segments per candidate, each printed twice. Short lines
 * survive the lossy console capture; the segment index makes gaps obvious. */
static void bw_dump_fields(uintptr_t p) {
#if BW_VENDOR_DEBUG
    static char line[128];
    unsigned seg, rep, i;
    for (seg = 0; seg < 0x100u; seg += 0x20u) {
        for (rep = 0; rep < 2; rep++) {
            char *o = line;
            *o++ = 'c';
            o = bw_hex_put(o, p, 8);
            *o++ = ':';
            o = bw_hex_put(o, seg, 2);
            *o++ = '=';
            for (i = 0; i < 0x20u; i += 8) {
                o = bw_hex_put(o, *(volatile uint64_t *)(p + seg + i), 16);
                *o++ = ',';
            }
            *o++ = '\n'; *o++ = '\r'; *o = 0;
            bw_log_text("[bootweb] ");
            bw_log_text(line);
        }
    }
#else
    (void)p;
#endif
}
static unsigned bw_find_refs(uintptr_t start, uintptr_t end, uintptr_t target) {
    uintptr_t p;
    unsigned found = 0;
    for (p = start; p + 8 <= end; p += 8) {
        uintptr_t q = *(volatile uint64_t *)p;
        if (q != target) continue;
        bw_log_text("[bootweb] ref=0x");
        bw_log_hex(p, 16);
        bw_log_text("\r\n");
        if (++found >= BW_DISCOVER_MAX) break;
    }
    return found;
}
/* struct mtd_oob_ops (64-bit): mode, pad, then five size_t, ooboffs, datbuf,
 * oobbuf. Offsets match include/linux/mtd/mtd.h of U-Boot 2021.01. */
struct bw_oob_ops {
    uint32_t mode;
    uint32_t pad_04;
    uint64_t len;
    uint64_t retlen;
    uint64_t ooblen;
    uint64_t oobretlen;
    uint32_t ooboffs;
    uint32_t pad_2c;
    uint8_t *datbuf;
    uint8_t *oobbuf;
};
/* mtd_info offsets confirmed by the two DRAM instances dumped above:
 * 0x38 name, 0x40 index, 0x48 ooblayout, 0x70 _erase, 0x80 _read (NULL),
 * 0x98 _read_oob, 0xa0 _write_oob, 0xf8 _block_isreserved. */
#define BW_MTD_INDEX      0x40u
#define BW_MTD_READ_OOB   0x98u
#define BW_MTD_BLOCK_BAD  0x100u
#define BW_IMAGE_START    0x9E000000ull
#define BW_IMAGE_END      0xA0000000ull
typedef int (*bw_read_oob_fn)(void *mtd, uint64_t from, struct bw_oob_ops *ops);

/* Page-aligned reads through the discovered mtd_info. spinand_mtd_read also
 * accepts unaligned runs, but the bootweb port only ever asks for whole pages,
 * so keeping the loop page-sized avoids depending on that behaviour. */
static int bw_f7005_read(void *context, uint32_t offset, void *dst, size_t len) {
    static uint8_t tail[BW_PAGE_SIZE] __attribute__((aligned(64)));
    uint8_t *out = dst;
    uint64_t fn;
    size_t done = 0;
    (void)context;
    if (!bw_mtd || (offset & (BW_PAGE_SIZE - 1u))) return -1;
    fn = *(volatile uint64_t *)((uintptr_t)bw_mtd + BW_MTD_READ_OOB);
    if (fn < BW_IMAGE_START || fn >= BW_IMAGE_END) return -1;
    while (done < len) {
        struct bw_oob_ops ops;
        size_t chunk = len - done;
        int partial = chunk < BW_PAGE_SIZE;
        int rc;
        ops.mode = 0;           /* MTD_OPS_PLACE_OOB, mtd_read default */
        ops.pad_04 = 0;
        ops.len = BW_PAGE_SIZE; /* the driver always reads whole ECC pages */
        ops.retlen = 0;
        ops.ooblen = 0;
        ops.oobretlen = 0;
        ops.ooboffs = 0;
        ops.pad_2c = 0;
        ops.datbuf = partial ? tail : out + done;
        ops.oobbuf = 0;
        rc = (int)bw_ub_call((uintptr_t)fn, (uintptr_t)bw_mtd,
                             (uint64_t)(offset + done), (uintptr_t)&ops,
                             0, 0, 0, &bw_gd_ptr);
        if ((rc < 0 && rc != -117) || ops.retlen != BW_PAGE_SIZE) return -1;
        if (partial) {
            size_t i;
            for (i = 0; i < chunk; i++) out[done + i] = tail[i];
            done = len;
        } else {
            done += BW_PAGE_SIZE;
        }
    }
    return 0;
}
/* The nand.is_bad contract is BYTE OFFSET, like nand.read/erase: flash.c,
 * env.c and the page's own probe all pass `off`, never a block number. This
 * used to multiply by BW_ERASE_SIZE, so every query left the device
 * (0x4300000 * 0x20000) and the driver answered from nowhere -- the page
 * counted live blocks as bad and refused the self-upgrade with "not enough
 * good blocks", while U-Boot's own scan showed only three bad blocks in the
 * whole chip. The bounds check also fails closed instead of trusting the
 * driver with an impossible offset. */
static int bw_f7005_is_bad(void *context, uint32_t offset) {
    uint64_t fn;
    int rc;
    (void)context;
    if (!bw_mtd || offset >= bw_mtd->size || (offset & (BW_ERASE_SIZE - 1u))) return -1;
    fn = *(volatile uint64_t *)((uintptr_t)bw_mtd + BW_MTD_BLOCK_BAD);
    if (fn < BW_IMAGE_START || fn >= BW_IMAGE_END) return -1;
    rc = (int)bw_ub_call((uintptr_t)fn, (uintptr_t)bw_mtd,
                         (uint64_t)offset, 0, 0, 0, 0, &bw_gd_ptr);
    return rc < 0 ? -1 : (rc ? 1 : 0);
}
#if BW_USE_DISCOVERY && BW_VENDOR_WRITE_ENABLE
/* /api/reboot (PSCI SYSTEM_RESET).  Without write callbacks the port keeps
 * bw_no_reboot; only a build that can actually change flash unlocks a reset. */
static int bw_f7005_reboot(void *context) {
    (void)context;
    bw_log_text("[bootweb] resetting via PSCI SYSTEM_RESET\r\n");
    __asm__ volatile("dsb sy; isb" ::: "memory");
    bw_psci_system_reset();
    bw_log_text("[bootweb] PSCI reset returned\r\n");
    return -1;
}
#endif
#if BW_USE_DISCOVERY && (BW_F7005_WRITE_TEST || BW_VENDOR_WRITE_ENABLE)
/* Write entries from the same DRAM dump: _erase@0x70, _write_oob@0xa0.
 * _read/_write (0x80/0x88) are NULL for SPI NAND, so every page goes through
 * the oob path and the controller generates ECC. */
#define BW_MTD_ERASE      0x70u
#define BW_MTD_WRITE_OOB  0xa0u
typedef int (*bw_write_oob_fn)(void *mtd, uint64_t to, struct bw_oob_ops *ops);

static int bw_f7005_erase_block(uint32_t block) {
    struct bw_ub_erase_info instr = {0};
    uint64_t fn = *(volatile uint64_t *)((uintptr_t)bw_mtd + BW_MTD_ERASE);
    if (fn < BW_IMAGE_START || fn >= BW_IMAGE_END) return -1;
    instr.mtd = bw_mtd;
    instr.addr = block;
    instr.len = BW_ERASE_SIZE;
    return (int)bw_ub_call((uintptr_t)fn, (uintptr_t)bw_mtd, (uintptr_t)&instr,
                           0, 0, 0, 0, &bw_gd_ptr) == 0 ? 0 : -1;
}
static int bw_f7005_write_page(uint32_t offset, const void *page) {
    struct bw_oob_ops ops = {0};
    uint64_t fn = *(volatile uint64_t *)((uintptr_t)bw_mtd + BW_MTD_WRITE_OOB);
    int rc;
    if (fn < BW_IMAGE_START || fn >= BW_IMAGE_END) return -1;
    ops.mode = 0; /* MTD_OPS_PLACE_OOB, data page with generated ECC */
    ops.len = BW_PAGE_SIZE;
    ops.datbuf = (uint8_t *)page;
    rc = (int)bw_ub_call((uintptr_t)fn, (uintptr_t)bw_mtd, (uint64_t)offset,
                         (uintptr_t)&ops, 0, 0, 0, &bw_gd_ptr);
    return rc == 0 && ops.retlen == BW_PAGE_SIZE ? 0 : -1;
}
#if BW_F7005_WRITE_TEST
/* The single-block test only touches a block that is already erased, so losing
 * power mid-test cannot destroy data. */
#define BW_WTEST_START    0xb00000u  /* kernel window; only an erased block is chosen */
#define BW_WTEST_END      0xf00000u
static int bw_all_ff(const uint8_t *p, size_t n) {    while (n--) if (*p++ != 0xff) return 0;
    return 1;
}
static int bw_same_bytes(const uint8_t *a, const uint8_t *b, size_t n) {
    while (n--) if (*a++ != *b++) return 0;
    return 1;
}
static int bw_f7005_write_test(void) {
    static uint8_t page[BW_PAGE_SIZE] __attribute__((aligned(64)));
    uint32_t blk, chosen = 0, crc;
    unsigned pg, i;
    int rc = 0;
    bw_log_text("[bootweb] wtest: flags=0x");
    bw_log_hex(*(volatile uint32_t *)((uintptr_t)bw_mtd + 4u), 8);
    bw_log_text(" erase=0x");
    bw_log_hex(*(volatile uint64_t *)((uintptr_t)bw_mtd + BW_MTD_ERASE), 16);
    bw_log_text(" w_oob=0x");
    bw_log_hex(*(volatile uint64_t *)((uintptr_t)bw_mtd + BW_MTD_WRITE_OOB), 16);
    bw_log_text("\r\n");
    for (blk = BW_WTEST_START; blk < BW_WTEST_END; blk += BW_ERASE_SIZE) {
        if (bw_f7005_is_bad(0, blk) != 0) continue;
        if (bw_f7005_read(0, blk, bw_scratch, BW_ERASE_SIZE)) continue;
        if (!bw_all_ff(bw_scratch, BW_ERASE_SIZE)) continue;
        chosen = blk;
        break;
    }
    if (!chosen) {
        bw_log_text("[bootweb] wtest: no erased block in 0xb00000..0xf00000\r\n");
        return -1;
    }
    bw_log_text("[bootweb] wtest: block=0x");
    bw_log_hex(chosen, 8);
    bw_log_text("\r\n");
    if (bw_f7005_erase_block(chosen)) {
        bw_log_text("[bootweb] wtest: erase FAILED\r\n");
        return -1;
    }
    if (bw_f7005_read(0, chosen, bw_scratch, BW_ERASE_SIZE) ||
        !bw_all_ff(bw_scratch, BW_ERASE_SIZE)) {
        bw_log_text("[bootweb] wtest: erase verify FAILED\r\n");
        return -1;
    }
    bw_log_text("[bootweb] wtest: erase ok (all-ff)\r\n");
    for (pg = 0; pg < BW_ERASE_SIZE / BW_PAGE_SIZE; pg++)
        for (i = 0; i < BW_PAGE_SIZE; i++)
            bw_scratch[pg * BW_PAGE_SIZE + i] = (uint8_t)(0x5a ^ (uint8_t)i ^ (uint8_t)(pg * 7));
    crc = bw_crc32(bw_scratch, BW_ERASE_SIZE);
    for (pg = 0; pg < BW_ERASE_SIZE / BW_PAGE_SIZE; pg++) {
        if (bw_f7005_write_page(chosen + pg * BW_PAGE_SIZE, bw_scratch + pg * BW_PAGE_SIZE)) {
            bw_log_text("[bootweb] wtest: write FAILED at page ");
            bw_log_hex(pg, 2);
            bw_log_text("\r\n");
            rc = -1;
            break;
        }
    }
    if (rc == 0) {
        for (pg = 0; pg < BW_ERASE_SIZE / BW_PAGE_SIZE; pg++) {
            if (bw_f7005_read(0, chosen + pg * BW_PAGE_SIZE, page, BW_PAGE_SIZE) ||
                !bw_same_bytes(page, bw_scratch + pg * BW_PAGE_SIZE, BW_PAGE_SIZE)) {
                bw_log_text("[bootweb] wtest: verify FAILED at page ");
                bw_log_hex(pg, 2);
                bw_log_text("\r\n");
                rc = -1;
                break;
            }
        }
    }
    if (rc == 0) {
        bw_log_text("[bootweb] wtest: write+verify ok crc=0x");
        bw_log_hex(crc, 8);
        bw_log_text("\r\n");
    }
    if (bw_f7005_erase_block(chosen) ||
        bw_f7005_read(0, chosen, bw_scratch, BW_ERASE_SIZE) ||
        !bw_all_ff(bw_scratch, BW_ERASE_SIZE)) {
        bw_log_text("[bootweb] wtest: cleanup FAILED\r\n");
        return -1;
    }
    bw_log_text("[bootweb] wtest: cleanup ok, block erased again\r\n");
    return rc;
}
#endif /* BW_F7005_WRITE_TEST */
#endif /* discovery write helpers */
static int bw_f7005_read_test(void) {
    uint64_t fn = *(volatile uint64_t *)((uintptr_t)bw_mtd + BW_MTD_READ_OOB);
    uint64_t bad = *(volatile uint64_t *)((uintptr_t)bw_mtd + BW_MTD_BLOCK_BAD);
    int rc;
    bw_log_text("[bootweb] idx=");
    bw_log_hex(*(volatile uint32_t *)((uintptr_t)bw_mtd + BW_MTD_INDEX), 2);
    bw_log_text(" read_oob=0x"); bw_log_hex(fn, 16);
    bw_log_text(" isbad=0x"); bw_log_hex(bad, 16);
    bw_log_text("\r\n");
    rc = bw_f7005_read(0, 0, bw_scratch, BW_PAGE_SIZE);
    bw_log_text("[bootweb] rd rc=");
    bw_log_hex((uint32_t)rc, 8);
    bw_log_text(" bad0=");
    bw_log_hex((uint32_t)bw_f7005_is_bad(0, 0), 2);
    bw_log_text(" crc=");
    bw_log_hex(bw_crc32(bw_scratch, BW_PAGE_SIZE), 8);
    bw_log_text(" b0=");
    bw_log_hex(*(volatile uint64_t *)bw_scratch, 16);
    bw_log_text("\r\n");
    return rc;
}
/* Accepted: 2 KiB page, 128 KiB erase, 64 or 128 B OOB, 256 MiB.
 * The page/erase pair is mandatory because the image format depends on it; the
 * OOB size is not part of the format (writes go through MTD_OPS_PLACE_OOB and
 * let the driver place ECC), so both the spinand and the raw-nand parts pass.
 * The 128 MiB SKU carries a different partition table (the /part@128 sibling
 * node in the stock DTB), so it is reported as an unprofiled shape instead of
 * being run against the 256 MiB table. */
static int bw_mtd_candidate(uintptr_t p) {
    const struct bw_ub_mtd *m = (const struct bw_ub_mtd *)p;
    if (p & 7u) return 0;
    if (m->erasesize != BW_ERASE_SIZE || m->writesize != BW_PAGE_SIZE) return 0;
    if (m->oobsize != BW_MTD_OOB_SPI && m->oobsize != BW_MTD_OOB_RAW) return 0;
    return m->size == BW_FLASH_SIZE;
}
/* Near miss: right shape, wrong geometry. Printed once per distinct tuple so a
 * field unit reports what it actually has instead of just "not found". The
 * budget is tiny; this runs on every boot of a mismatched board only. */
static unsigned bw_near_miss(uintptr_t p, unsigned seen) {
    const struct bw_ub_mtd *m = (const struct bw_ub_mtd *)p;
    static uint32_t log_size[4], log_erase[4], log_page[4], log_oob[4];
    unsigned i;
    if (seen >= 4u) return seen;
    if (m->writesize != 0x800u && m->writesize != 0x1000u) return seen;
    if (m->erasesize != 0x20000u && m->erasesize != 0x40000u) return seen;
    if (m->size != 0x08000000u && m->size != 0x10000000u && m->size != 0x20000000u) return seen;
    for (i = 0; i < seen; i++)
        if (log_size[i] == (uint32_t)m->size && log_erase[i] == m->erasesize &&
            log_page[i] == m->writesize && log_oob[i] == m->oobsize) return seen;
    log_size[seen] = (uint32_t)m->size; log_erase[seen] = m->erasesize;
    log_page[seen] = m->writesize; log_oob[seen] = m->oobsize;
    bw_log_text("[bootweb] mtd-shape size=0x"); bw_log_hex(log_size[seen], 8);
    bw_log_text(" erase=0x"); bw_log_hex(m->erasesize, 8);
    bw_log_text(" page=0x"); bw_log_hex(m->writesize, 8);
    bw_log_text(" oob=0x"); bw_log_hex(m->oobsize, 4);
    bw_log_text("\r\n");
    return seen + 1u;
}
/* Reading m->name is only safe when the pointer stays inside the scanned DRAM
 * window; a false-positive candidate can otherwise point anywhere. */
static void bw_log_mtd_name(uintptr_t p) {
    const struct bw_ub_mtd *m = (const struct bw_ub_mtd *)p;
    uintptr_t n = (uintptr_t)m->name;
    bw_log_text(" name=");
    if (n < BW_SCAN_START || n + 12u >= BW_SCAN_END) { bw_log_text("?\r\n"); return; }
    if (bw_same_text((const char *)n, BW_MTD_NAME_SPI)) bw_log_text("spi-nand0");
    else if (bw_same_text((const char *)n, BW_MTD_NAME_RAW)) bw_log_text("nand0");
    else bw_log_text("other");
    bw_log_text("\r\n");
}
static int bw_discover_mtd(void) {
    uintptr_t p, str;
    unsigned found = 0, refs = 0, missed = 0;
    bw_log_text("[bootweb] scan 0x9e000000-0xa0000000\r\n");
    str = bw_find_text(BW_SCAN_START, BW_SCAN_END, BW_MTD_NAME_SPI);
    if (!str) str = bw_find_text(BW_SCAN_START, BW_SCAN_END, BW_MTD_NAME_RAW);
    bw_log_text("[bootweb] name-str=0x");
    bw_log_hex(str, 16);
    bw_log_text("\r\n");
    if (str) refs = bw_find_refs(BW_SCAN_START, BW_SCAN_END, str);
    bw_log_text("[bootweb] refs=");
    bw_log_hex(refs, 2);
    bw_log_text("\r\n");
    for (p = BW_SCAN_START; p + BW_DUMP_BYTES < BW_SCAN_END; p += 8) {
        if (!bw_mtd_candidate(p)) {
            /* Only pay for the near-miss probe when nothing matched yet. */
            if (!found) missed = bw_near_miss(p, missed);
            continue;
        }
        /* Prefer index 0: that is the instance behind nand_info[0]. */
        if (!bw_mtd || *(volatile uint32_t *)(p + BW_MTD_INDEX) == 0) {
            bw_mtd = (struct bw_ub_mtd *)p;
            bw_log_text("[bootweb] mtd geo=0x"); bw_log_hex((uint32_t)bw_mtd->size, 8);
            bw_log_text("/0x"); bw_log_hex(bw_mtd->erasesize, 8);
            bw_log_text("/0x"); bw_log_hex(bw_mtd->writesize, 8);
            bw_log_text("/0x"); bw_log_hex(bw_mtd->oobsize, 4);
            bw_log_mtd_name(p);
        }
        bw_dump_fields(p);
        if (++found >= BW_DISCOVER_MAX) break;
    }
    bw_log_text("[bootweb] mtd candidates=");
    bw_log_hex(found, 2);
    bw_log_text("\r\n");
    if (bw_mtd) bw_f7005_read_test();
    return (found || refs) ? 0 : -1;
}
#endif

/* ---- read-only NAND through the measured ECC path ---- */
#if !BW_USE_DISCOVERY
static int bw_nand_init(void) {
    uintptr_t slot = (uintptr_t)bw_ub_addr(BW_UB_NAND_INFO0);
    struct bw_ub_mtd *mtd = *(struct bw_ub_mtd **)slot;
    if (mtd == 0 || (uintptr_t)mtd < 0x9F000000ull || (uintptr_t)mtd >= 0xA0000000ull) return -1;
    if (mtd->size != BW_FLASH_SIZE || mtd->erasesize != BW_ERASE_SIZE ||
        mtd->writesize != BW_PAGE_SIZE || mtd->oobsize == 0 || mtd->name == 0) return -1;
#if BW_VENDOR_WRITE_ENABLE
    /* Mutating calls are only valid on the exact image measured in P7.1. */
    if (bw_ub_delta != (uintptr_t)BW_UB_WRITE_DELTA) return -1;
    /* Both carriers were measured on this pinout: the static table addresses
     * are U-Boot's, not the NAND driver's, so "nand0" is as valid as
     * "spi-nand0" as long as the geometry above matched. */
    if (!(mtd->flags & BW_MTD_WRITEABLE) ||
        !(bw_same_text(mtd->name, BW_MTD_NAME_SPI) || bw_same_text(mtd->name, BW_MTD_NAME_RAW))) return -1;
    if (!bw_ptr_in_uboot((uintptr_t)bw_ub_addr(BW_UB_MTD_ERASE)) ||
        !bw_ptr_in_uboot((uintptr_t)bw_ub_addr(BW_UB_MTD_WRITE)) ||
        !bw_ptr_in_uboot((uintptr_t)bw_ub_addr(BW_UB_DO_RESET))) return -1;
#endif
    bw_mtd = mtd;
    return 0;
}
static int bw_nand_is_bad(void *context, uint32_t offset) {
    int rc;
    bw_block_isbad_fn fn = (bw_block_isbad_fn)bw_ub_addr(BW_UB_BLOCK_ISBAD);
    (void)context;
    if (!bw_mtd || offset >= bw_mtd->size || (offset & (BW_ERASE_SIZE - 1u))) return -1;
    rc = bw_ub_call((uintptr_t)fn, (uintptr_t)bw_mtd, (uintptr_t)offset,
                    0, 0, 0, 0, &bw_gd_ptr);
    if (rc < 0) return -1;
    return rc ? 1 : 0;
}
static int bw_nand_read(void *context, uint32_t offset, void *dst, size_t length) {
    bw_nand_read_fn fn = (bw_nand_read_fn)bw_ub_addr(BW_UB_NAND_READ);
    size_t done = 0;
    (void)context;
    if (!bw_mtd || length == 0 || (offset & (BW_PAGE_SIZE - 1u)) ||
        (uint64_t)offset + length > bw_mtd->size) return -1;
    while (done < length) {
        size_t chunk = length - done;
        size_t want, got = 0;
        if (chunk > BW_ERASE_SIZE) chunk = BW_ERASE_SIZE;
        want = chunk;
        if (bw_ub_call((uintptr_t)fn, (uintptr_t)bw_mtd, (uintptr_t)(offset + done),
                       (uintptr_t)&want, (uintptr_t)&got, (uintptr_t)chunk,
                       (uintptr_t)((uint8_t *)dst + done), &bw_gd_ptr) != 0) return -1;
        if (got != chunk) return -1;
        done += chunk;
    }
    return 0;
}
#endif /* !BW_PLATFORM_F7005 */

#if BW_VENDOR_WRITE_ENABLE
/* ---- measured write/reset callbacks (kernel+root spans) ---- */
static int bw_write_in_window(uint32_t offset, uint32_t length) {
    uint64_t end = (uint64_t)offset + length;
    if (offset >= BW_WRITE_START && end <= BW_WRITE_END) return 1;
    if (offset >= BW_ROOT_START && end <= BW_ROOT_END) return 1;
    if (offset >= BW_ENV_START && end <= BW_ENV_END) return 1;
    return 0;
}
#if BW_USE_DISCOVERY
/* Discovered write symbols: these wrap the self-discovered erase and
 * _write_oob entries, still bounded by the same window checks. The SG350H
 * window is empty, so the window check fails closed on that board. */
static int bw_f7005_erase_checked(void *context, uint32_t block) {
    (void)context;
    if (!bw_mtd || (block & (BW_ERASE_SIZE - 1u)) || block >= bw_mtd->size) return -1;
    if (!bw_write_in_window(block, BW_ERASE_SIZE)) return -1;
    return bw_f7005_erase_block(block);
}
static int bw_f7005_write_checked(void *context, uint32_t offset, const void *page) {
    (void)context;
    if (!bw_mtd || (offset & (BW_PAGE_SIZE - 1u))) return -1;
    if (!bw_write_in_window(offset, BW_PAGE_SIZE)) return -1;
    return bw_f7005_write_page(offset, page);
}
#endif
#if !BW_USE_DISCOVERY
static int bw_nand_erase(void *context, uint32_t block) {
    struct bw_ub_erase_info instr;
    bw_mtd_erase_fn fn = (bw_mtd_erase_fn)bw_ub_addr(BW_UB_MTD_ERASE);
    (void)context;
    if (!bw_mtd || (block & (BW_ERASE_SIZE - 1u)) || block >= bw_mtd->size) return -1;
    if (!bw_write_in_window(block, BW_ERASE_SIZE)) return -1;
    bw_zero_bytes(&instr, sizeof(instr));
    instr.mtd = bw_mtd;
    instr.addr = block;
    instr.len = BW_ERASE_SIZE;
    if (bw_ub_call((uintptr_t)fn, (uintptr_t)bw_mtd, (uintptr_t)&instr,
                   0, 0, 0, 0, &bw_gd_ptr) != 0) return -1;
    return 0;
}
static int bw_nand_write_page(void *context, uint32_t offset, const void *page) {
    bw_mtd_write_fn fn = (bw_mtd_write_fn)bw_ub_addr(BW_UB_MTD_WRITE);
    size_t retlen = 0;
    (void)context;
    if (!bw_mtd || (offset & (BW_PAGE_SIZE - 1u))) return -1;
    if (!bw_write_in_window(offset, BW_PAGE_SIZE)) return -1;
    if (bw_ub_call((uintptr_t)fn, (uintptr_t)bw_mtd, (uintptr_t)offset,
                   (uintptr_t)BW_PAGE_SIZE, (uintptr_t)&retlen,
                   (uintptr_t)page, 0, &bw_gd_ptr) != 0) return -1;
    return retlen == BW_PAGE_SIZE ? 0 : -1;
}
static int bw_ub_reboot(void *context) {
    bw_do_reset_fn fn = (bw_do_reset_fn)bw_ub_addr(BW_UB_DO_RESET);
    (void)context;
    if (!bw_ub_delta) return -1;
    bw_log_text("[bootweb] resetting via do_reset\r\n");
    __asm__ volatile("dsb sy; isb" ::: "memory");
    bw_ub_call((uintptr_t)fn, 0, 0, 0, 0, 0, 0, &bw_gd_ptr);
    return -1; /* do_reset does not return; keep a defined fallback. */
}
#endif /* !BW_USE_DISCOVERY */
#endif

/* ---- one-shot RAM boot (SG350H vendor U-Boot) ----
 * Locate do_bootm at RUNTIME from the cmd_rep table, never from a bare guessed
 * address: the bootm record's `name` field must point at the literal "bootm"
 * and its `usage` at the known help string, and `handler` must land inside the
 * relocated U-Boot code window. Any mismatch refuses the boot (fail closed).
 * The record link address comes from static analysis of the exact boot.bin
 * this adapter already gate-checks; relocation turns it into the live address. */
#if BW_PLATFORM_SG350H && BW_VENDOR_RAM_ENABLE
#define BW_BOOTM_REC_LINK 0x88093a50ull
static int bw_same_at(uintptr_t p,const char *text) {
    unsigned i;
    if(!p)return 0;
    for(i=0;text[i];i++)
        if((unsigned char)*(volatile unsigned char *)(p+i)!=(unsigned char)text[i])return 0;
    return *(volatile unsigned char *)(p+i)==0;
}
static void bw_hex_addr(char *out,uintptr_t v) {
    static const char hx[]="0123456789abcdef";
    char tmp[16];unsigned n=0,i;
    out[0]='0';out[1]='x';
    if(!v) {out[2]='0';out[3]=0;return;}
    while(v) {tmp[n++]=hx[v&15u];v>>=4;}
    for(i=0;i<n;i++)out[2+i]=tmp[n-1-i];
    out[2+n]=0;
}
static int bw_ram_boot(void *context,void *fit,size_t fit_len) {
    uintptr_t rec,name,usage,handler;
    char addr[24];char *argv[3];
    const volatile unsigned char *f=(const volatile unsigned char *)fit;
    (void)context;
    if(!bw_ub_delta||!fit||fit_len<8u)return -1;
    /* FIT magic is big-endian d0 0d fe ed, whatever the host byte order. */
    if(f[0]!=0xd0u||f[1]!=0x0du||f[2]!=0xfeu||f[3]!=0xedu) {
        bw_log_text("[bootweb] ram-boot: not a FIT image\r\n");return -1;
    }
    rec=(uintptr_t)BW_BOOTM_REC_LINK+bw_ub_delta;
    name=*(volatile uint64_t *)(rec+0x00u);
    usage=*(volatile uint64_t *)(rec+0x20u);
    handler=*(volatile uint64_t *)(rec+0x18u);
    if(!bw_ptr_in_uboot(name)||!bw_ptr_in_uboot(usage)||!bw_ptr_in_uboot(handler)||
       !bw_same_at(name,"bootm")||
       !bw_same_at(usage,"boot application image from memory")) {
        bw_log_text("[bootweb] ram-boot: bootm cmd_tbl verification failed\r\n");
        return -1;
    }
    bw_hex_addr(addr,(uintptr_t)fit);
    argv[0]="bootm";argv[1]=addr;argv[2]=0;
    bw_log_text("[bootweb] ram-boot: bootm ");bw_log_text(addr);bw_log_text("\r\n");
    __asm__ volatile("dsb sy; isb" ::: "memory");
    /* int do_bootm(cmd_tbl *cmdtp,int flag,int argc,char *const argv[]).
     * bw_ub_call restores x18=gd and maps a0..a5 to x0..x5. Does not return
     * once the kernel is entered. */
    bw_ub_call(handler,(uintptr_t)rec,0,2,(uintptr_t)argv,0,0,&bw_gd_ptr);
    return -1; /* reachable only if bootm rejected the image */
}
#endif /* BW_PLATFORM_SG350H && BW_VENDOR_RAM_ENABLE */

/* ---- Ethernet: measured driver callbacks, RAM-only RX hook for one recv ---- */
/* Entered only through bw_rx_hook_entry, which preserves U-Boot's x18. */
void bw_rx_hook_c(void *address, int length) {
#if BW_VENDOR_DEBUG
    static int rxlog;
#endif
    uint8_t copy[BW_MAX_FRAME];
    if (length < 14 || (unsigned)length > BW_MAX_FRAME) return;
    /* Reaches here only for a frame the NPU actually handed to U-Boot's recv(),
     * so it is proof the RX path is up -- see bw_rx_seen. */
    bw_rx_seen = 1;
#if BW_VENDOR_DEBUG
    if (rxlog < 6) {
        const uint8_t *p = (const uint8_t *)address;
        rxlog++;
        bw_log_text("[bootweb] rxframe len=0x");
        bw_log_hex((uint64_t)(unsigned)length, 4);
        bw_log_text(" src=");
        bw_log_hex(p[6], 2); bw_log_text(":"); bw_log_hex(p[7], 2); bw_log_text(":");
        bw_log_hex(p[8], 2); bw_log_text(":"); bw_log_hex(p[9], 2); bw_log_text(":");
        bw_log_hex(p[10], 2); bw_log_text(":"); bw_log_hex(p[11], 2);
        bw_log_text(" sink=");
        bw_log_hex(bw_rx.receive ? 1u : 0u, 1);
        bw_log_text("\r\n");
    }
#endif
    bw_copy_bytes(copy, address, (size_t)length); /* copy before DMA buffer reuse */
    if (bw_rx.receive) bw_rx.receive(bw_rx.context, copy, (size_t)length);
}
#if BW_USE_DISCOVERY
/* The vendor recv() hands each received frame to an optional callback that is
 * loaded from a page-relative 8-byte slot, with a compiled-in default:
 *   adrp Xn, page
 *   ldr  Xt, [Xn, #imm]    ; the hook, NULL on a cold boot
 *   cbnz Xt, 1f
 *   ...  bl <default handler>
 *   b    2f
 * 1: ldr  Xt, [Xn, #imm]
 *   ...  blr Xt             ; X0 = frame, W1 = length & 0x3ff
 * 2:
 *
 * Disassembled on this F7005MV3 U-Boot (2026-11-26, recv=0x9f6cadb4): the real
 * slot is page 0x9f76a000 + 0xa60 = 0x9f76aa60. An earlier version matched the
 * first `ldr Xt,[Xn,#0xe0]` in the same function, which is an unrelated pointer
 * read, so the patch never reached the RX path: every frame went to the default
 * handler, rxframe never fired and poll returned 0 forever.
 *
 * Locate the slot structurally, not by a fixed offset: the ldr must be followed
 * by `cbnz Xt` and, within the next 16 instructions, by `blr Xt`; then resolve
 * the matching adrp and use the ldr's own immediate. */
static uintptr_t bw_eth_scan_hook_slot(void) {
    const uint32_t *p = (const uint32_t *)(uintptr_t)bw_eth->recv;
    uintptr_t base = (uintptr_t)bw_eth->recv;
    int i, j, k;
    for (i = 0; i + 20 < (int)(0x8000u / 4u); i++) {
        uint32_t ins = p[i];
        unsigned rn, rt;
        int blr = 0;
        if ((ins & 0xFFC00000u) != 0xF9400000u) continue; /* ldr Xt,[Xn,#imm12] */
        rn = (ins >> 5) & 0x1Fu;
        rt = ins & 0x1Fu;
        if ((p[i + 1] & 0xFF000000u) != 0xB5000000u) continue; /* cbnz Xt */
        if ((p[i + 1] & 0x1Fu) != rt) continue;
        for (k = 2; k <= 16; k++)
            if ((p[i + k] & 0xFFFFFC1Fu) == 0xD63F0000u &&
                ((p[i + k] >> 5) & 0x1Fu) == rt) { blr = 1; break; }
        if (!blr) continue;
        for (j = 1; j <= 8 && i - j >= 0; j++) {
            uint32_t a = p[i - j];
            int64_t imm, off;
            uintptr_t apc, page;
            if ((a & 0x9F000000u) != 0x90000000u) continue; /* adrp Xd,page */
            if ((a & 0x1Fu) != rn) continue;
            imm = ((int64_t)((a >> 5) & 0x7FFFFu) << 2) | ((a >> 29) & 3u);
            if (imm & (1 << 20)) imm -= (1 << 21);
            off = imm << 12;
            apc = base + (uintptr_t)(i - j) * 4u;
            page = (apc & ~0xFFFull) + (uintptr_t)off;
            return page + (uintptr_t)(((ins >> 10) & 0xFFFu) * 8u);
        }
    }
#if BW_PLATFORM_F7005
    return (uintptr_t)bw_eth->recv + BW_ETH_HOOK_FROM_RECV;
#else
    /* The fallback offset is an F7005MV3 measurement; guessing it on a
     * different vendor build could clobber arbitrary U-Boot data. Fail
     * closed instead: bw_eth_poll_frames() refuses to install a hook. */
    return 0;
#endif
}
static uintptr_t bw_eth_hook_slot(void) { return bw_eth_scan_hook_slot(); }
#else
static uintptr_t bw_eth_hook_slot(void) { return (uintptr_t)bw_ub_addr(BW_UB_ETH_RX_HOOK); }
#endif
static int bw_eth_init(void) {
#if BW_USE_DISCOVERY
    /* The vendor image exposes no eth_current symbol, so locate the unique
     * eth0 eth_device by name and require all four driver callbacks to point
     * into the relocated U-Boot. Measured 2026-11-17: state=1 (halted by the
     * preceding tftpboot), mac@0x14=00:29:47:00:00:32 (matches env ethaddr). */
    uintptr_t p;
    struct bw_ub_eth_dev *dev = 0;
    for (p = BW_SCAN_START; p + 0x60u < BW_SCAN_END; p += 8) {
        struct bw_ub_eth_dev *d = (struct bw_ub_eth_dev *)p;
        if (d->name[0] != 'e' || d->name[1] != 't' || d->name[2] != 'h' ||
            d->name[3] != '0' || d->name[4] != 0) continue;
        if (!bw_ptr_in_uboot((uintptr_t)d->init) || !bw_ptr_in_uboot((uintptr_t)d->send) ||
            !bw_ptr_in_uboot((uintptr_t)d->recv) || !bw_ptr_in_uboot((uintptr_t)d->halt))
            continue;
        dev = d;
        break;
    }
    if (!dev) return -1;
#else
    uintptr_t slot = (uintptr_t)bw_ub_addr(BW_UB_ETH_CURRENT);
    struct bw_ub_eth_dev *dev = *(struct bw_ub_eth_dev **)slot;
    if (dev == 0 || (uintptr_t)dev < 0x9F000000ull || (uintptr_t)dev >= 0xA0000000ull) return -1;
    if (!bw_ptr_in_uboot((uintptr_t)dev->init) || !bw_ptr_in_uboot((uintptr_t)dev->send) ||
        !bw_ptr_in_uboot((uintptr_t)dev->recv)) return -1;
#endif
    bw_eth = dev;
    bw_copy_bytes(bw_mac, dev->mac, sizeof(bw_mac));
    return 0;
}
#if BW_PLATFORM_SG350H
/* ---- bring lan1's PHY back at entry (warm reboot out of Linux) -----------
 * A cold boot is not the only way into bootweb, and it is the only one that
 * leaves the PHY in a usable state. The GPY211C is powered from outside the
 * SoC: Linux powers it down when lan1 goes away on shutdown, and the warm
 * reset that `reboot` performs does not touch it. U-Boot's board init then
 * finds a powered-down PHY, prints "mac N link down" for every MAC, and its
 * gpy211_init only writes the profile registers -- nothing ever powers the PHY
 * back up, so lan1 never links and bootweb receives no frame at all (measured:
 * a cold boot enters over lan1 inside the window, the same board after
 * `reboot` does not, and the console never shows "phy status changed").
 *
 * So do it here, before the vendor init that scans the ports: reset the PHY
 * through the same MDIO wrapper gpy211_init uses, then re-run that init so the
 * PHY ends in the configuration U-Boot expects rather than its reset defaults.
 * Addresses/prologues were measured on this board (2026-12-07) and every one
 * is re-validated before the first call -- an unverified address is never
 * jumped into, and any mismatch just leaves the old behaviour in place. */
#define BW_UB_MDIO_WRAPPER          0x880504a4u  /* (id, phy, reg, val, flag=2, delay) */
#define BW_UB_MDIO_WRAPPER_PROLOGUE 0xa9bf7bfdu  /* stp x29, x30, [sp, #-0x10]! */
#define BW_UB_MDIO_GPY211_ID        0x880ab96cu  /* u8, filled by the U-Boot probe */
#define BW_UB_GPY211_INIT           0x88053ac0u  /* no arguments, uses that id */
#define BW_UB_GPY211_PROLOGUE       0xa9be7bfdu  /* stp x29, x30, [sp, #-0x20]! */
#define BW_GPY211_PHY_ADDR          7u
#define BW_GPY211_REG_BMCR          0x00u
#define BW_GPY211_REG_BMSR          0x01u
#define BW_GPY211_BMSR_LINK         0x0004u  /* bit2, latches low: read twice */
#define BW_GPY211_REG_VENDOR_STATUS 0x11u    /* measured: 0x0004 with link up */
#define BW_GPY211_BMCR_RESET        0x8000u
#define BW_GPY211_BMCR_PWRDOWN      0x0800u  /* bit11: measured set after Linux */

/* --probe-only build: measure instead of repair (see bw_sg350h_probe). */
#ifndef BW_SG350H_PROBE_ONLY
#define BW_SG350H_PROBE_ONLY 0
#endif

/* ---- raw C22 MDIO: the only way to SEE what the PHY really holds ----------
 * The U-Boot mdio wrapper parks its result in a slot that is always read back
 * as zero, so every earlier attempt was write-only: the console said "reset
 * done" because that was our own print, never the PHY's answer. The MDIO
 * controller is plain MMIO and is already clocked by the time bootweb runs
 * (U-Boot printed "mdio_miiphy_initialize ok" on this very boot), so drive it
 * directly and print the registers. Layout from 250-mdio-zx279133.patch:
 *   +0x04 WRITE_DATA   +0x08 READ_DATA   +0x10 STATUS(bit0=DONE)
 *   +0x14 CONTROL: reg[4:0] phy[9:5] op[11:10](1=wr 2=rd) C22[12] START[14]
 * Read-only, no bus side effects beyond a normal C22 transaction. */
#define BW_MDIO_IO_BASE     0x14f02000u
#define BW_MDIO_IO_WR       (BW_MDIO_IO_BASE + 0x04u)
#define BW_MDIO_IO_RD       (BW_MDIO_IO_BASE + 0x08u)
#define BW_MDIO_IO_STATUS   (BW_MDIO_IO_BASE + 0x10u)
#define BW_MDIO_IO_CONTROL  (BW_MDIO_IO_BASE + 0x14u)
#define BW_MDIO_IO_SELECT   0x18e0u  /* C22|phy=7, no op, no start */
#define BW_MDIO_IO_READ     0x58e0u  /* SELECT | op=2(rd) | start */
#define BW_MDIO_IO_WRITE    0x54e0u  /* SELECT | op=1(wr) | start */

/* lan1's Uni SerDes reset lines (DT: <&local_reset 4 rx>, <&local_reset 5 tx>).
 * Measured cold boot: 0x1333 -- bits 4 and 5 both set. Measured after
 * `reboot` out of Linux: 0x1313 -- bit5 (tx) left asserted. Nothing leaves
 * the SoC while it is asserted, which is why every PHY-side repair so far
 * could look right and still receive nothing. */
#define BW_LOCAL_RESET_70       0x10e10070u
#define BW_LOCAL_RESET_SERDES   0x0030u  /* bit4 = rx reset, bit5 = tx reset */

static unsigned bw_mdio_io_in(unsigned reg) {
    unsigned v;
    *(volatile uint32_t *)BW_MDIO_IO_STATUS = 0u;
    *(volatile uint32_t *)BW_MDIO_IO_CONTROL = BW_MDIO_IO_READ | (reg & 0x1fu);
    bw_spin_ms(2u);
    v = *(volatile uint32_t *)BW_MDIO_IO_RD;
    *(volatile uint32_t *)BW_MDIO_IO_CONTROL = BW_MDIO_IO_SELECT | (reg & 0x1fu);
    *(volatile uint32_t *)BW_MDIO_IO_STATUS = 0u;
    return v & 0xffffu;
}

static void bw_mdio_io_out(unsigned reg, unsigned value) {
    *(volatile uint32_t *)BW_MDIO_IO_WR = value;
    *(volatile uint32_t *)BW_MDIO_IO_STATUS = 0u;
    *(volatile uint32_t *)BW_MDIO_IO_CONTROL = BW_MDIO_IO_WRITE | (reg & 0x1fu);
    bw_spin_ms(2u);
    *(volatile uint32_t *)BW_MDIO_IO_CONTROL = BW_MDIO_IO_SELECT | (reg & 0x1fu);
    *(volatile uint32_t *)BW_MDIO_IO_STATUS = 0u;
}

static void bw_mdio_report(unsigned reg) {
    bw_log_text(" r");
    bw_log_hex((uint64_t)reg, 2);
    bw_log_text("=0x");
    bw_log_hex((uint64_t)bw_mdio_io_in(reg), 4);
}

/* Read-only dump taken BEFORE anything is touched, so a cold boot and a warm
 * reboot can be compared field by field: whatever differs is what Linux left
 * behind, and that -- not a guess -- decides what entry has to repair. */
static void bw_sg350h_probe(void) {
    bw_log_text("[bootweb] probe: mdio-status=0x");
    bw_log_hex((uint64_t)(*(volatile uint32_t *)BW_MDIO_IO_STATUS), 8);
    bw_log_text(" topcrm-44=0x");
    bw_log_hex((uint64_t)(*(volatile uint32_t *)0x10e10044u), 8);
    bw_log_text(" local-reset-70=0x");
    bw_log_hex((uint64_t)(*(volatile uint32_t *)0x10e10070u), 8);
    bw_log_text("\r\n[bootweb] probe: phy7");
    bw_mdio_report(0u);   /* BMCR  : bit11=pwr-down bit12=AN-en bit15=reset */
    bw_mdio_report(1u);   /* BMSR  : bit2=link(ltch) bit8=ext-cap */
    bw_mdio_report(2u);   /* PHYID1 */
    bw_mdio_report(3u);   /* PHYID2 */
    bw_mdio_report(4u);   /* ANAR  */
    bw_mdio_report(5u);   /* ANLPAR */
    bw_mdio_report(9u);   /* 1000BASE-T control */
    bw_mdio_report(0x11u);/* vendor status (GPY211 link/speed lives here) */
    bw_log_text("\r\n");
}

#if !BW_SG350H_PROBE_ONLY
static int bw_gpy211_revive(void) {
    static int attempted;
    volatile uint32_t *init;
    uint32_t rst;
    unsigned bmcr, need_serdes, need_phy;
    if (attempted) return 0;
    attempted = 1;

    /* Two things differ between a cold boot into bootweb and one reached by
     * rebooting out of Linux, and both were measured on this board rather
     * than assumed (see bw_sg350h_probe):
     *   local-reset 0x10e10070  0x1333 cold  vs 0x1313 warm -- bit4, lan1's
     *       serdes rx reset, is left asserted, and while it is asserted no
     *       frame can reach the SoC whatever the PHY does;
     *   PHY7 BMCR               0x3040 cold  vs 0x3840 warm -- bit11, power
     *       down, is left set by Linux's phy_power_off, so the PHY is off.
     * Repair only what is actually wrong, so a cold boot (the one path that
     * still works) is never touched. */
    rst = *(volatile uint32_t *)BW_LOCAL_RESET_70;
    bmcr = bw_mdio_io_in(BW_GPY211_REG_BMCR);
    need_serdes = ((rst & BW_LOCAL_RESET_SERDES) != BW_LOCAL_RESET_SERDES);
    need_phy = ((bmcr & BW_GPY211_BMCR_PWRDOWN) != 0u);
    bw_log_text("[bootweb] revive: reset70=0x");
    bw_log_hex((uint64_t)rst, 8);
    bw_log_text(" bmcr=0x");
    bw_log_hex((uint64_t)bmcr, 4);
    bw_log_text(need_serdes || need_phy ? " -> repairing\r\n"
                                       : " -> healthy, untouched\r\n");
    if (!need_serdes && !need_phy) return 0;

    if (need_serdes) {
        /* Read-modify-write: every other bit keeps its value, so the only
         * change is the one measured (0x1313 -> 0x1333). 20 ms for the serdes
         * to come back up before the PHY is asked to negotiate over it. */
        *(volatile uint32_t *)BW_LOCAL_RESET_70 = rst | BW_LOCAL_RESET_SERDES;
        bw_spin_ms(20u);
        bw_log_text("[bootweb] revive: serdes rx+tx reset released 0x");
        bw_log_hex((uint64_t)rst, 8);
        bw_log_text(" -> 0x");
        bw_log_hex((uint64_t)(*(volatile uint32_t *)BW_LOCAL_RESET_70), 8);
        bw_log_text("\r\n");
    }

    if (need_phy) {
        /* Soft reset through the controller, then read BMCR back. Every
         * earlier attempt reported "reset done" by printing its own message;
         * here the read-back is the evidence, and it is what makes this
         * attempt different from diag1/2/4/5. */
        bw_mdio_io_out(BW_GPY211_REG_BMCR, BW_GPY211_BMCR_RESET);
        bw_spin_ms(50u);
        bmcr = bw_mdio_io_in(BW_GPY211_REG_BMCR);
        bw_log_text("[bootweb] revive: BMCR after reset=0x");
        bw_log_hex((uint64_t)bmcr, 4);
        bw_log_text("\r\n");
        /* Back into the configuration U-Boot expects, not reset defaults. */
        if (bw_ub_delta) {
            init = (volatile uint32_t *)(BW_UB_GPY211_INIT + bw_ub_delta);
            if (bw_ptr_in_uboot((uintptr_t)init) && *init == BW_UB_GPY211_PROLOGUE) {
                bw_ub_call(BW_UB_GPY211_INIT + bw_ub_delta, 0, 0, 0, 0, 0, 0, &bw_gd_ptr);
                bw_log_text("[bootweb] revive: gpy211 init re-run\r\n");
            } else {
                bw_log_text("[bootweb] revive: gpy211 init skipped\r\n");
            }
        }
        bw_spin_ms(100u);
    }

    /* Wait for the copper side to finish autoneg before the caller runs the
     * vendor init. Measured on this board: when that init runs while the link
     * is still negotiating, it prints "mac 0..4 link down", brings the ports
     * up in that state, and the serdes coming up later (portscan triggers it,
     * console shows "2.5G full-duplex") still leaves rx at zero. A cold boot
     * never hits this because U-Boot had the link up long before bootweb ran.
     * BMSR bit2 latches low, so read twice: the first read clears the latch,
     * the second is the current state. Bounded by BW_COPPER_WAIT_MS so an
     * unplugged cable only costs that budget and never hangs the boot.
     *
     * Measured 2026-12-10 (diag8, warm reboot): 5 s was NOT enough -- the log
     * shows "phy link NOT up after 0x1388 ms" (= 5000 ms, the printer is hex),
     * eth_init then ran with lan1 down, and the serdes only reached 2.5G later
     * from the re-scan, which still left rx at zero. The copper side needs to
     * be up BEFORE the first init, so the wait is now long enough to cover a
     * link partner that has to re-negotiate from scratch, and it prints its
     * progress so the next measurement says exactly how long that takes. */
    {
        unsigned waited = 0u, up = 0u, bmsr = 0u, v11 = 0u, next_log = 0u;
        while (waited < BW_COPPER_WAIT_MS) {
            (void)bw_mdio_io_in(BW_GPY211_REG_BMSR); /* clear the link latch */
            bmsr = bw_mdio_io_in(BW_GPY211_REG_BMSR);
            if (bmsr & BW_GPY211_BMSR_LINK) { up = 1u; break; }
            bw_spin_ms(200u);
            waited += 200u;
            if (waited >= next_log) {
                v11 = bw_mdio_io_in(BW_GPY211_REG_VENDOR_STATUS);
                if (v11 & 0x0004u) { up = 1u; break; }
                bw_log_text("[bootweb] revive: copper wait 0x");
                bw_log_hex((uint64_t)waited, 4);
                bw_log_text(" ms bmsr=0x");
                bw_log_hex((uint64_t)bmsr, 4);
                bw_log_text(" r11=0x");
                bw_log_hex((uint64_t)v11, 4);
                bw_log_text("\r\n");
                next_log = waited + 4000u;
            }
        }
        bw_log_text(up ? "[bootweb] revive: phy link up after "
                       : "[bootweb] revive: phy link NOT up after ");
        bw_log_hex((uint64_t)waited, 4);
        bw_log_text(" ms bmsr=0x");
        bw_log_hex((uint64_t)bmsr, 4);
        bw_log_text(" r11=0x");
        bw_log_hex((uint64_t)v11, 4);
        bw_log_text("\r\n");
    }
    return 0;
}
#endif /* !BW_SG350H_PROBE_ONLY */
#endif /* BW_PLATFORM_SG350H */

static int bw_eth_start(void *context) {
    void *bd;
    int rc;
    (void)context;
    if (!bw_eth) return -1;
#if BW_VENDOR_DEBUG
    bw_log_text("[bootweb] ethstate=0x");
    bw_log_hex((uint64_t)(uint32_t)bw_eth->state, 8);
    bw_log_text(" dev=0x");
    bw_log_hex((uint64_t)(uintptr_t)bw_eth, 16);
    bw_log_text("\r\n");
#endif
    /* tftpboot ends with eth_halt(), so the MAC is passive (state 1) even
     * though the device is fully initialised. Re-enter init() exactly as
     * U-Boot does for a second network command after that halt: the driver's
     * one-shot board-init flag is still set, so it only re-enables each
     * MAC/port (verified on this board with ping). Then mark the device
     * ACTIVE (state 2) so later calls skip the redundant init. */
    if (bw_eth->state == 2) return 0;
#if BW_PLATFORM_SG350H
    /* Before the port scan below, not after: a powered-down PHY has to be
     * revived first, otherwise this init again sees "link down" and disables
     * the port it just failed to find a link on. The probe line is always
     * printed -- it is the comparison baseline -- and the repair that follows
     * only touches what the probe found wrong. */
    bw_sg350h_probe();
#if !BW_SG350H_PROBE_ONLY
    (void)bw_gpy211_revive();
#endif
#endif
    bd = *(void **)bw_gd_ptr; /* gd->bd, the slot eth_init() passes */
    rc = bw_ub_call((uintptr_t)bw_eth->init, (uintptr_t)bw_eth, (uintptr_t)bd,
                    0, 0, 0, 0, &bw_gd_ptr);
#if BW_VENDOR_DEBUG
    bw_log_text("[bootweb] ethinit rc=0x");
    bw_log_hex((uint64_t)(uint32_t)rc, 8);
    bw_log_text("\r\n");
#endif
    if (rc < 0) {
        bw_log_text("[bootweb] eth-start init failed\r\n");
        return -1;
    }
#if BW_PLATFORM_SG350H
    /* U-Boot's mdio_miiphy_initialize path runs a chip-0x4425c hook that clears
     * bit0 of 0x19004000 and prints "rx data disable" (seen on this board's
     * console right after "Net:"). No enable exists anywhere in the image, so
     * keep the bit set as a cheap safeguard. On this board the read-back shows
     * 0x3 -> 0x3, i.e. the bit was never actually cleared, so this is NOT the
     * reason RX was dead -- the switch-port disable below is. */
    {
        volatile uint32_t *rxctl = (volatile uint32_t *)0x19004000u;
        uint32_t before = *rxctl;
        *rxctl = before | 1u;
#if BW_VENDOR_DEBUG
        bw_log_text("[bootweb] rxctl 0x");
        bw_log_hex(before, 8);
        bw_log_text(" -> 0x");
        bw_log_hex(*rxctl, 8);
        bw_log_text("\r\n");
#endif
    }
#endif
    /* Port enable/disable is edge triggered: the vendor port init (chip
     * 0x4425c -> 0x581d8) reads each switch port's PHY state once and calls
     * port_disable (0x57dbc) on every port it sees with link down; a port is
     * only re-enabled when a later scan observes "phy status changed".
     *
     * Measured on this board: at init time all five GE MACs still report
     * "link down", and the console shows "mac 1 phy status changed: 100M
     * full-duplex" only ~20 s later, after this standalone program has
     * returned and the vendor boot code re-inits the network. A single fixed
     * delay therefore cannot cover it (2.8 s was far too short), so the
     * re-scan is driven from the poll loop instead -- see
     * bw_eth_rescan_ports(). Keeping start() fast also keeps the whole probe
     * window available for the browser. */
    bw_eth->state = 2;
    return 0;
}
static int bw_eth_send_frame(void *context, const void *frame, size_t length) {
    (void)context;
    if (!bw_eth || length < 14 || length > BW_MAX_FRAME) return -1;
    return bw_ub_call((uintptr_t)bw_eth->send, (uintptr_t)bw_eth, (uintptr_t)frame,
                      (uintptr_t)length, 0, 0, 0, &bw_gd_ptr) < 0 ? -1 : 0;
}
#if BW_PLATFORM_SG350H
/* Read back the switch-port enable bits that port_enable (0x57e3c) sets:
 * 0x19040000 + port*0x40000 for GE ports 0..3. (bits 0|1) == 3 means the port
 * is forwarding to the CPU port again. The CPU port (0x15900000) is left out
 * on purpose: it is enabled from reset, so including it would mask the case we
 * are looking for. */
static unsigned bw_eth_ports_enabled(void) {
    static const uintptr_t port[4] = { 0x19040000u, 0x19080000u, 0x190c0000u,
                                       0x19100000u };
    unsigned i, n = 0;
    for (i = 0; i < sizeof(port) / sizeof(port[0]); i++) {
        if ((*(volatile uint32_t *)port[i] & 3u) == 3u) n++;
    }
    return n;
}
/* Published to bw_serve() as platform.rx_alive: "can an inbound frame reach
 * the listener yet?". A frame already handed to the RX hook answers that
 * unconditionally, including for lan1, which bw_eth_ports_enabled() cannot
 * see. Otherwise a GE port forwarding to the CPU port again is accepted as
 * good enough, because it is what the vendor scan itself just achieved. */
static int bw_rx_alive(void *context) {
    (void)context;
    if (bw_rx_seen) return 1;
    return bw_eth_ports_enabled() != 0;
}
/* Re-run the vendor eth init so its port scan can re-enable a port whose PHY
 * finished auto-negotiation after the first scan had already disabled it. The
 * board-init one-shot flag is set by now, so this is one mdelay(200) plus the
 * seven-port scan -- it does not redo the board bring-up. */
static int bw_eth_rescan_ports(void) {
    void *bd;
    int rc;
    if (!bw_eth || !bw_eth->init) return -1;
    bd = *(void **)bw_gd_ptr; /* gd->bd, the slot eth_init() passes */
    rc = bw_ub_call((uintptr_t)bw_eth->init, (uintptr_t)bw_eth, (uintptr_t)bd,
                    0, 0, 0, 0, &bw_gd_ptr);
    bw_spin_ms(20u); /* let the switch register writes settle before reading back */
    return rc < 0 ? -1 : 0;
}
#endif
static int bw_eth_poll_frames(void *context, void (*receive)(void *, const void *, size_t), void *rx_context) {
#if BW_VENDOR_DEBUG
    static int rxhook_logged;
    static int poll_logged;
#endif
    uintptr_t *hook;
    uintptr_t saved;
    int rc;
    (void)context;
    if (!bw_eth || !receive) return -1;
#if BW_PLATFORM_SG350H
    /* Drive the port re-scan from here instead of from start(): the PHY link
     * comes up an unpredictable time AFTER the first scan, and only a scan
     * that sees the new link state re-enables the port.
     *
     * Two corrections over the first version, both measured on hardware
     * (warm reboot out of Linux, lan1 cable in, serial log):
     *   - The stop test used to be bw_eth_ports_enabled() alone, which reads
     *     only the four GE ports (lan2..lan4). lan1 is XMAC0 and is not one of
     *     them, so a lan1-only cable kept the count at 0 and the loop burned
     *     its fixed 24 scans (~17 s) and then stopped rescanning for good --
     *     any link arriving later could never be enabled. A received frame is
     *     now equally valid proof, and it covers lan1.
     *   - The budget is wall time (BW_PORTSCAN_MS), not a scan count, because
     *     the cadence is not the thing the link honours.
     * Rescanning as a whole stays: removing it (earlier experiment) left the
     * port disabled and bootweb received nothing at all. */
    {
        static uint64_t next_scan, scan_end;
        static int finished;
        uint64_t now = bw_milliseconds(0);
        if (!next_scan) {
            next_scan = now + 400u;
            scan_end = now + BW_PORTSCAN_MS;
        }
        if (!finished && now >= next_scan) {
            if (bw_rx_seen || bw_eth_ports_enabled() != 0) {
                finished = 1; /* frames flow (or a GE port forwards): the race is over */
            } else if (now < scan_end) {
                int sc = bw_eth_rescan_ports();
                (void)sc; /* only the debug build prints it */
                next_scan = now + 700u;
#if BW_VENDOR_DEBUG
                bw_log_text("[bootweb] portscan rc=0x");
                bw_log_hex((uint64_t)(uint32_t)sc, 8);
                bw_log_text(" enabled=0x");
                bw_log_hex((uint64_t)bw_eth_ports_enabled(), 8);
                bw_log_text(" rx=0x");
                bw_log_hex((uint64_t)bw_rx_seen, 1);
                bw_log_text("\r\n");
#endif
            } else {
                finished = 1; /* budget spent without a link: boot, never spin forever */
            }
        }
    }
#endif
    hook = (uintptr_t *)bw_eth_hook_slot();
    if (!hook) return -1; /* structural scan found no RX hook slot */
    saved = *hook;
#if BW_VENDOR_DEBUG
    if (!rxhook_logged) {
        rxhook_logged = 1;
        bw_log_text("[bootweb] rxhook recv=0x");
        bw_log_hex((uint64_t)(uintptr_t)bw_eth->recv, 16);
        bw_log_text(" slot=0x");
        bw_log_hex((uint64_t)(uintptr_t)hook, 16);
        bw_log_text(" val=0x");
        bw_log_hex((uint64_t)saved, 16);
        bw_log_text("\r\n");
    }
#endif
    if (saved) return -1; /* another owner is installed: never clobber it */
    bw_rx.receive = receive;
    bw_rx.context = rx_context;
    *hook = (uintptr_t)bw_rx_hook_entry;
    rc = bw_ub_call((uintptr_t)bw_eth->recv, (uintptr_t)bw_eth, 0, 0, 0, 0, 0,
                    &bw_gd_ptr);
    *hook = saved; /* restore immediately, even if recv failed */
#if BW_VENDOR_DEBUG
    if (poll_logged < 8) {
        poll_logged++;
        bw_log_text("[bootweb] poll rc=0x");
        bw_log_hex((uint64_t)(uint32_t)rc, 8);
        bw_log_text("\r\n");
    }
#endif
    return rc < 0 ? -1 : 0;
}
static uint32_t bw_random32(void *context) {
    uint64_t now;
    uint32_t x;
    (void)context;
    now = bw_cntvct();
    x = bw_random_state ^ (uint32_t)now ^ (uint32_t)(now >> 32) ^ 0x9e3779b9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    bw_random_state = x;
    return x;
}

/* D4 per-boot random token: this board has no measured hardware RNG yet, so the
 * value mixes CNTVCT samples, the MAC and the reloc offset and is deliberately
 * labelled non-cryptographic (lab strength only, never for production). It is
 * regenerated on every boot and is never persisted to flash/env. */
static void bw_make_token(char out[65]) {
    uint8_t seed[64];
    uint32_t i;
    for (i = 0; i < 5; i++) {
        uint32_t spin;
        uint64_t v = bw_cntvct();
        for (spin = 0; spin < (i + 1u) * 97u; spin++) __asm__ volatile("nop");
        v ^= bw_cntvct() << 7;
        seed[i * 8 + 0] = (uint8_t)(v >> 0);
        seed[i * 8 + 1] = (uint8_t)(v >> 8);
        seed[i * 8 + 2] = (uint8_t)(v >> 16);
        seed[i * 8 + 3] = (uint8_t)(v >> 24);
        seed[i * 8 + 4] = (uint8_t)(v >> 32);
        seed[i * 8 + 5] = (uint8_t)(v >> 40);
        seed[i * 8 + 6] = (uint8_t)(v >> 48);
        seed[i * 8 + 7] = (uint8_t)(v >> 56);
    }
    bw_copy_bytes(seed + 40, bw_mac, sizeof(bw_mac));
    seed[46] = (uint8_t)(bw_ub_delta >> 8);
    seed[47] = (uint8_t)bw_ub_delta;
    bw_sha256(seed, sizeof(seed), out);
}

/* Locked placeholders until the measured read path is installed below. */
static int bw_no_bad(void *context, uint32_t block) { (void)context; (void)block; return -1; }
static int bw_no_read(void *context, uint32_t offset, void *dst, size_t length) {
    (void)context; (void)offset; (void)dst; (void)length; return -1;
}
/* Mutating callbacks: ALWAYS -1, no profile or argument can unlock them. */
static int bw_no_erase(void *context, uint32_t block) { (void)context; (void)block; return -1; }
static int bw_no_write_page(void *context, uint32_t offset, const void *page) {
    (void)context; (void)offset; (void)page; return -1;
}
static int bw_no_verify_boot(void *context, const void *stage2, size_t length) {
    (void)context; (void)stage2; (void)length; return -1;
}
static void bw_progress(void *context, const char *phase, uint32_t done, uint32_t total) {
    (void)context; (void)done; (void)total;
    bw_log_text("[bootweb] "); bw_log_text(phase ? phase : "?"); bw_log_text("\r\n");
}

static int bw_no_listen(void *context, uint32_t ipv4, uint16_t port) {
    (void)context; (void)ipv4; (void)port; return -1;
}
static int bw_no_accept(void *context) { (void)context; return -1; }
static int bw_no_recv(void *context, int stream, void *dst, size_t length, uint32_t timeout_ms) {
    (void)context; (void)stream; (void)dst; (void)length; (void)timeout_ms; return -1;
}
static int bw_no_send(void *context, int stream, const void *src, size_t length) {
    (void)context; (void)stream; (void)src; (void)length; return -1;
}
static void bw_no_close(void *context, int stream) { (void)context; (void)stream; }
static void bw_no_poll(void *context) { (void)context; }
static int bw_no_reboot(void *context) { (void)context; return -1; }
static int bw_no_stop(void *context) { (void)context; return 0; }
#endif

/* Read-only bring-up: relocates U-Boot symbols, opens the NAND read path and
 * publishes the installed stage2 hash. Safe to run on a normal boot so the
 * entry gate can inspect the env block without starting the network stack. */
int bw_vendor_probe(struct bw_platform *p) {
#if !BW_VENDOR_RAM_ENABLE
    (void)p;
    return -1; /* hard stop: default build never starts the service */
#else
    char base[65];
    if (!p) return -1;
    p->serial_log = bw_serial_log_snapshot; /* read-only, for /api/diag */
    p->log = bw_log_text; /* UART + ring: /api/log shows the entry reason too */
    /* Keep every mutating and unverified path locked until reads are proven. */
    p->nand.context = p;
    p->nand.capabilities = 0; /* every write/backup gate stays locked */
    p->nand.is_bad = bw_no_bad;
    p->nand.read = bw_no_read;
    p->nand.erase = bw_no_erase;
    p->nand.write_page = bw_no_write_page;
    p->nand.oob_bytes = 0;
    p->nand.verify_boot = bw_no_verify_boot;
    p->nand.watchdog = 0; /* leave U-Boot's watchdog configuration alone */
    p->nand.progress = bw_progress;
    p->context = p;
    p->upload = 0;
    p->upload_capacity = 0;
    p->scratch = bw_scratch;
    p->scratch_capacity = sizeof(bw_scratch);
    p->token[0] = 0;
#if BW_PLATFORM_F7005
    p->layout = BW_LAYOUT_F7005;
#elif BW_PLATFORM_SG350H
    /* Refined by the runtime stock/ZWRT probe below. */
    p->layout = BW_LAYOUT_SG350H;
#else
    p->layout = BW_LAYOUT_D840N;
#endif
    p->listen = bw_no_listen;
    p->accept = bw_no_accept;
    p->recv = bw_no_recv;
    p->send = bw_no_send;
    p->close = bw_no_close;
    p->poll = bw_no_poll;
    p->milliseconds = bw_milliseconds;
    p->reboot = bw_no_reboot;
    p->stop_requested = bw_no_stop;
#if BW_PLATFORM_SG350H
    /* Lets bw_serve() keep the entry window open while the PHY is still
     * negotiating, bounded by BW_LINK_WAIT_MS. Only this board has the slow
     * lan1 bring-up the probe exists for. */
    p->rx_alive = bw_rx_alive;
#else
    p->rx_alive = 0;
#endif
#if BW_PLATFORM_SG350H && BW_VENDOR_RAM_ENABLE
    p->ram_boot = bw_ram_boot; /* fail-closed until /api/ram-boot validates a FIT */
#else
    p->ram_boot = 0;
#endif
    /* First line on the wire: which build this is. /api/state reports the same
     * string, so a serial log and the page can be matched without guessing. */
    bw_log_text("[bootweb] version " BW_VERSION "\r\n");
#if BW_VENDOR_WRITE_ENABLE
    bw_progress(p, "attach-gate-open (kernel+dtb writes need token+confirm)", 0, 0);
#else
    bw_progress(p, "attach-gate-open (write/erase/reset locked)", 0, 0);
#endif

    if (bw_ub_init()) {
        bw_progress(p, "attach-rejected: U-Boot reloc ABI mismatch", 0, 0);
        return -1;
    }
    bw_log_text("[bootweb] uboot reloc off=0x");
    bw_log_hex(bw_ub_delta, 8);
    bw_log_text(" addr=0x");
    bw_log_hex(BW_UB_LINK_BASE + bw_ub_delta, 8);
    bw_log_text("\r\n");

#if BW_USE_DISCOVERY
    /* Self-discovery route: the vendor image yields no measured symbol
     * addresses, so locate struct mtd_info by geometry and use its own
     * read_oob/isbad callbacks. The SG350H write window covers only the
     * bootweb slot (self-upgrade); the 24 MiB upload buffer serves the DTB
     * probe and the in-RAM package task. */
#if !BW_PLATFORM_SG350H
    (void)base;
#endif
    if (bw_discover_mtd()) {
        bw_progress(p, "discover-rejected: mtd_info not found in DRAM", 0, 0);
        return -1;
    }
#if BW_PLATFORM_SG350H
    /* Fingerprint gate: the BTL block 0x0..0x20000 is constant across the
     * vendor firmware and ZWRT (neither writes the boot partition), so the
     * same image is gated on both. Fail closed on any mismatch: the console
     * always logs the measured hash so a new unit can be re-measured and
     * rebuilt with --sg350h-base. */
    if (bw_f7005_read(0, BW_PROBE_START, bw_upload, BW_PROBE_SIZE)) {
        bw_progress(p, "probe-rejected: BTL block read failed", 0, 0);
        return -1;
    }
    bw_sha256(bw_upload, BW_PROBE_SIZE, base);
    bw_log_text("[bootweb] nand: read ok, base sha256=");
    bw_log_text(base);
    bw_log_text("\r\n");
    if (!BW_PROBE_BASE[0] || !bw_same_text(base, BW_PROBE_BASE)) {
        bw_progress(p, "probe-rejected: installed BTL hash mismatch/unmeasured", 0, 0);
        return -1;
    }
    /* Runtime layout pick, same image for stock and ZWRT: page 0 of
     * 0x200000 is the stock kernel0 (ZTE header 99..44..55..aa..) under the
     * vendor firmware and PEB 0 of ubiconcat0 (UBI# EC header) under ZWRT.
     * A wrong guess only selects which package validator rejects the
     * upload, so it fails closed either way. */
    if (bw_f7005_read(0, BW_SG350H_UBICONCAT0_OFFSET, bw_scratch, BW_PAGE_SIZE)) {
        bw_progress(p, "probe-rejected: layout probe read failed", 0, 0);
        return -1;
    }
    if (bw_scratch[0] == 'U' && bw_scratch[1] == 'B' &&
        bw_scratch[2] == 'I' && bw_scratch[3] == '#')
        p->layout = BW_LAYOUT_SG350H;
    else
        p->layout = BW_LAYOUT_SG350H_STOCK;
    bw_log_text("[bootweb] sg350h layout id=");
    bw_log_hex((uint32_t)p->layout, 1);
    bw_log_text("\r\n");
#endif
#if BW_F7005_WRITE_TEST
    (void)bw_f7005_write_test();
#endif
    p->nand.read = bw_f7005_read;
    p->nand.is_bad = bw_f7005_is_bad;
    /* The spare size is the chip's, not the board's: 128 B on the SPI-NAND
     * carrier, 64 B on parallel NAND (a few parts 128 B). */
    p->nand.oob_bytes = bw_mtd ? bw_mtd->oobsize : 0;
    p->upload = bw_upload;
    p->upload_capacity = sizeof(bw_upload);
#if BW_VENDOR_WRITE_ENABLE
    p->nand.capabilities = BW_REQUIRED | BW_CAP_ROOT_WRITE | BW_CAP_NATIVE_LAYOUT;
#if BW_PLATFORM_SG350H
    /* /api/bootcmd (bw_env_set) is the only env writer on this board: it edits
     * one variable of the 512 KiB block and keeps the rest. The 128 KiB D840N
     * repair template is refused for both SG350H layouts in serve_one(), so the
     * bit cannot reach bw_env_repair(). */
    p->nand.capabilities |= BW_CAP_ENV_REPAIR;
#endif
    p->nand.erase = bw_f7005_erase_checked;
    p->nand.write_page = bw_f7005_write_checked;
    p->reboot = bw_f7005_reboot;
#if BW_PLATFORM_SG350H
    bw_progress(p, "attach: per-partition writes open above 0x180000 (U-Boot code closed)", 0, 0);
#else
    bw_progress(p, "attach-readwrite: kernel+dtb+root install unlocked", 0, 0);
#endif
#else
    bw_progress(p, "attach-readonly: mtd discovered, writes locked", 0, 0);
#endif
    return 0;
#else
    /* BW_BASE for this RAM-trial build is the measured installed stage2
     * (tools/build.py INSTALLED_STAGE2): this board runs the layer2 boot
     * image, which differs from pristine boot.bin by 76 B inside the
     * 0x80000-0xa0000 environment block. */
    if (bw_nand_init() || bw_nand_read(0, BW_PROBE_START, bw_upload, BW_PROBE_SIZE)) {
        bw_progress(p, "probe-rejected: NAND ECC read unavailable", 0, 0);
        return -1;
    }
    bw_sha256(bw_upload, BW_PROBE_SIZE, base);
    /* Always log the measured value: an unmeasured layout-4 build can be booted
     * once to read the fingerprint off the console, then rebuilt with
     * --f7005-base <sha256>. Empty expected value fails closed. */
    bw_log_text("[bootweb] nand: read ok, base sha256=");
    bw_log_text(base);
    bw_log_text("\r\n");
    if (!BW_PROBE_BASE[0] || !bw_same_text(base, BW_PROBE_BASE)) {
        bw_progress(p, "probe-rejected: installed code hash mismatch/unmeasured", 0, 0);
        return -1;
    }

    p->nand.read = bw_nand_read;
    p->nand.is_bad = bw_nand_is_bad;
    p->nand.oob_bytes = bw_mtd ? bw_mtd->oobsize : 0;
    p->upload = bw_upload;
    p->upload_capacity = sizeof(bw_upload);
#if BW_VENDOR_WRITE_ENABLE
    /* 2026-11-08 batch B: ROOT_WRITE + NATIVE_LAYOUT + ENV_REPAIR opened.
     * Root is the full 236 MiB @0x1400000 in the rebuilt d840n-ubi table
     * (the old 241 MiB @0xf00000 span is retired with the legacy tables);
     * env repair is the separate 0x180000..0x1a0000 window. Recovery layout
     * stays closed (bit 6 = 0). */
    p->nand.capabilities = BW_REQUIRED | BW_CAP_ROOT_WRITE | BW_CAP_NATIVE_LAYOUT;
#if !BW_PLATFORM_F7005
    /* The F7005 env template is not written until its erase window is measured. */
    p->nand.capabilities |= BW_CAP_ENV_REPAIR;
#endif
    p->nand.erase = bw_nand_erase;
    p->nand.write_page = bw_nand_write_page;
    p->reboot = bw_ub_reboot;
#endif
    return 0;
#endif /* !BW_PLATFORM_F7005 */
#endif
}

int bw_vendor_net(struct bw_platform *p) {
#if !BW_VENDOR_RAM_ENABLE
    (void)p;
    return -1;
#else
    uint32_t i;
    if (!p) return -1;
    if (bw_eth_init()) {
        bw_progress(p, "attach-rejected: eth0 ABI unavailable", 0, 0);
        return -1;
    }
    bw_log_text("[bootweb] eth0 mac=");
    for (i = 0; i < sizeof(bw_mac); i++) {
        bw_log_hex(bw_mac[i], 2);
        if (i + 1u < sizeof(bw_mac)) bw_uart_putc(':');
    }
    bw_log_text("\r\n");

    bw_eth_ops.context = 0;
    bw_copy_bytes(bw_eth_ops.mac, bw_mac, sizeof(bw_mac));
    bw_eth_ops.start = bw_eth_start;
    bw_eth_ops.send_frame = bw_eth_send_frame;
    bw_eth_ops.poll_frames = bw_eth_poll_frames;
    bw_eth_ops.milliseconds = bw_milliseconds;
    bw_eth_ops.random32 = bw_random32;
    bw_eth_ops.watchdog = 0;
    if (bw_lwip_bind(p, &bw_eth_ops)) {
        bw_progress(p, "attach-rejected: lwIP bind failed", 0, 0);
        return -1;
    }
    if (bw_eth_start(0)) {
        bw_progress(p, "attach-rejected: eth start failed", 0, 0);
        return -1;
    }
    bw_make_token(p->token);
    bw_log_text("[bootweb] token=");
    bw_log_text(p->token);
    bw_log_text("\r\n");
#if BW_VENDOR_WRITE_ENABLE
    bw_progress(p, "attach-write-net-ready (root+kernel+dtb+env)", 0, 0);
#else
    bw_progress(p, "attach-readonly-net-ready", 0, 0);
#endif
    return 0;
#endif
}

int bw_vendor_attach(struct bw_platform *p, int argc, char *const argv[]) {
    (void)argc;
    (void)argv;
    if (p) p->token[0] = 0;
    if (bw_vendor_probe(p)) return -1;
    return bw_vendor_net(p);
}
