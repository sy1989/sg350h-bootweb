/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BOOTWEB_H
#define BOOTWEB_H
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#define BW_API __declspec(dllexport)
#else
#define BW_API __attribute__((visibility("default")))
#endif

#define BW_BOARD "skyworth_sk-d840n"
/* Displayed on the recovery page and /api/state. tools/build.py overrides this
 * with "<date>-<git sha>[-dirty]" so an image can never be mistaken for a
 * different build; the literal is only what a bare editor compile sees. */
#ifndef BW_VERSION
#define BW_VERSION "unversioned"
#endif
/* F7005MV3: no vendor stage2 window (secure boot owns 0x0..0x280000), UBI root
 * and a completely different partition table (layout 1). Kept as separate
 * constants so the D840N builds cannot drift. */
#define BW_BOARD_F7005 "zte_f7005mv3"
#define BW_FDT_F7005 "zte,f7005mv3"
/* ZTE/STAR SG350H (ZX279133). The OpenWrt image names the board star_sg350h and
 * the device tree keeps star,sg350h as the first compatible string. */
#define BW_BOARD_SG350H "star_sg350h"
#define BW_FDT_SG350H "star,sg350h"
/* The vendor kernel (stock firmware) ships a different DTB: its root
 * compatible is the platform id "zte,133" and the flash map is published as
 * /soc/nand@01000000/partitions (compatible "dynamic-partitions") pointing at
 * /part@256 or /part@128 by phandle. See the BW_SG350H_STOCK_* block. */
#define BW_FDT_SG350H_STOCK "zte,133"
/* The installed-stage2 fingerprint has no default: it must be supplied by the
 * build (BW_INSTALLED_BASE for device/RAM builds, BW_TEST_BASE for tests).
 * Host tools take it from the selected layout's table entry instead. */
#ifndef BW_TEST_BASE
#ifdef BW_INSTALLED_BASE
#define BW_BASE BW_INSTALLED_BASE
#endif
#else
#define BW_BASE BW_TEST_BASE
#endif
/* F7005 fingerprint window is the read-only first erase block (0x0..0x20000).
 * Empty by default: an unmeasured build fails closed for layout 1 instead of
 * accepting any board. Supply -DBW_BASE_F7005="..." from tools/build.py. */
#ifndef BW_BASE_F7005
#ifdef BW_TEST_BASE_F7005
#define BW_BASE_F7005 BW_TEST_BASE_F7005
#else
#define BW_BASE_F7005 ""
#endif
#endif
/* F7005 boards in the field use at least these two U-Boot builds. Keep one
 * bootweb image usable on both; a base outside the whitelist still starts the
 * service, but the page shows a warning and the user decides whether to flash. */
#define BW_BASE_F7005_N19 "becab8d8baae720bfd80600863f9272bf2431632aa5245935bc27df861539ae0"
#define BW_BASE_F7005_N22 "8b8a9c40d6a3834b01900cb551d4c5194e27b226f6a9fb6ed9dee474ae7b4940"
#define BW_FLASH_SIZE 0x10000000u
#define BW_ERASE_SIZE 0x20000u
#define BW_PAGE_SIZE 0x800u
#define BW_MAX_UPLOAD 0x0fa10000u
#define BW_STAGE2_START 0x20000u
#define BW_STAGE2_END 0x180000u
#define BW_STAGE2_SIZE (BW_STAGE2_END - BW_STAGE2_START)
#define BW_ERROR_SIZE 192u

/* Recovery service address. Deliberately outside the vendor U-Boot's own
 * ipaddr subnet so a laptop can hold both without re-addressing, and
 * overridable at build time: -DBW_IPV4=0xc0a80102u (192.168.1.2) or
 * tools/build.py --ip 192.168.1.2. The same value feeds the lwIP netif, the
 * listener and the page, so a build can never half-move to a new address. */
#ifndef BW_IPV4
#define BW_IPV4 0xc0a80102u
#endif
#ifndef BW_PORT
#define BW_PORT 80u
#endif
#define BW_IPV4_A ((uint8_t)((BW_IPV4 >> 24) & 0xffu))
#define BW_IPV4_B ((uint8_t)((BW_IPV4 >> 16) & 0xffu))
#define BW_IPV4_C ((uint8_t)((BW_IPV4 >> 8) & 0xffu))
#define BW_IPV4_D ((uint8_t)(BW_IPV4 & 0xffu))
/* Unattended boot (`bootm 0x93000000` without `serve`) listens this long for
 * the first real browser request before returning to U-Boot: a network request
 * is the trigger, a closed window is a normal boot. 0 disables the window and
 * keeps the old "probe and return" behaviour. */
#ifndef BW_PROBE_WINDOW_MS
#define BW_PROBE_WINDOW_MS 5000u
#endif

/* d840n-ubi: D840N after the 2026-11-17 rebuild (docs/
 * PARTITION-UBI-D840N-20261117.md §2). bootweb moved out of the boot tail
 * block into a standalone 1 MiB partition @0x200000; kernel grew to 16 MiB
 * @0x300000; the vendor "parameter tags" and sealed "factory" slots are gone;
 * the data area is one 236 MiB UBI container @0x1400000 (squashfs "rootfs"
 * static volume + ubifs "rootfs_data"). The boot partition is read-only after
 * migration, so the fingerprint window stays stage2 and the write floor rises
 * to the kernel partition. */
#define BW_UBI_D840N_OFFSET 0x1400000u
#define BW_UBI_D840N_CAPACITY 0xec00000u
#define BW_KERNEL_D840N_OFFSET 0x300000u
#define BW_KERNEL_D840N_CAPACITY 0x1000000u
#define BW_DTB_D840N_OFFSET 0x1300000u
/* V13 layer2 fingerprint (2026-11-18): stage2 window 0x20000..0x180000 of the
 * V13 boot image (block 4 default env reads bootweb from its own partition).
 * The only D840N table verifies against this value. */
#ifndef BW_BASE_V13
#ifdef BW_TEST_BASE_V13
#define BW_BASE_V13 BW_TEST_BASE_V13
#else
#define BW_BASE_V13 "0909b96af91909eda0b005cc7bf89712bb60ff9dc38ecb1b0af9b9d801ed6ab7"
#endif
#endif
/* Only three tables are supported. Counts below are DT nodes, not just writable
 * partitions: D840N has 5 usable partitions plus a read-only u-boot-env node
 * overlapping boot (6 nodes); F7005 has 7 usable partitions (u-boot,
 * u-boot-env, others, parameter tags, bootweb, kernel, ubi) plus the
 * "whole flash" aggregate node (8 nodes); SG350H has 7 real partitions and no
 * alias/env node, and the kernel additionally sees the concat view (see the
 * BW_SG350H_* block). Older D840N generations are intentionally not
 * recognised; such a unit must be re-flashed with the current table first. */
enum bw_layout { BW_LAYOUT_D840N = 0, BW_LAYOUT_F7005 = 1,
                 BW_LAYOUT_SG350H = 2, BW_LAYOUT_SG350H_STOCK = 3,
                 BW_LAYOUT_COUNT = 4 };
/* SG350H (ZX279133, ZWRT/ImmortalWrt) physical NAND table, measured from the
 * installed sg350h-inner.dtb (the /soc/nand-controller@1000000 and
 * /soc/spi@10d0f000 views describe the same flash; boot mode picks one):
 *   boot          2M @0x000000  BTL/BL2 + U-Boot + 512K env, read-only
 *   ubiconcat0   32M @0x00200000
 *   kernel1      32M @0x02200000 480B ZTE header + FIT + squashfs (running slot)
 *   others        6M @0x04200000 BootImageNum tag @+0, ZXICVID @+0x580000, RO
 *   parameter tags 4M @0x04800000 vendor param store (JFFS2-shaped 0x1985
 *                                records, not mountable; SN/MAC in `paramtag`,
 *                                optics tables in `UX3361.ini`), read-only
 *   ubiconcat1  179M @0x04c00000
 *   GN25L95_datas 1M @0x0ff00000 optical calibration, read-only
 * The kernel attaches one ubi0 device over concat(ubiconcat0, ubiconcat1) =
 * 211M (/soc/ubi-concat), so the root is NOT one contiguous span: the two
 * halves are separated by kernel1. The layout struct cannot express that, so
 * this table publishes the concat halves instead of a root_offset/capacity. */
#define BW_SG350H_BOOT_OFFSET 0x0u
#define BW_SG350H_BOOT_SIZE 0x200000u
/* The BTL erase block at the start of "boot": the same bytes the fingerprint
 * below covers. It is the last thing a --allow-uboot-write=code build still
 * refuses to write, because losing it means TTL recovery. */
#define BW_SG350H_BTL_SIZE 0x20000u
#define BW_SG350H_UBICONCAT0_OFFSET 0x200000u
#define BW_SG350H_UBICONCAT0_SIZE 0x2000000u
#define BW_SG350H_KERNEL1_OFFSET 0x2200000u
#define BW_SG350H_KERNEL1_SIZE 0x2000000u
#define BW_SG350H_OTHERS_OFFSET 0x4200000u
#define BW_SG350H_OTHERS_SIZE 0x600000u
#define BW_SG350H_TAGS_OFFSET 0x4800000u
#define BW_SG350H_TAGS_SIZE 0x400000u
#define BW_SG350H_UBICONCAT1_OFFSET 0x4c00000u
#define BW_SG350H_UBICONCAT1_SIZE 0xb300000u
#define BW_SG350H_VID_OFFSET 0xff00000u
#define BW_SG350H_VID_SIZE 0x100000u
/* Whole ubi0 capacity; a root image may never exceed this. */
#define BW_SG350H_UBI_SIZE (BW_SG350H_UBICONCAT0_SIZE + BW_SG350H_UBICONCAT1_SIZE)
/* Fingerprint window is the read-only first erase block (BTL/BL2). The U-Boot
 * body at 0x20000..0xC22E8 stays outside it so a future recovery image can
 * replace it without invalidating every package. Default is the value measured
 * on this unit (vendor boot dump, 0x0..0x20000); override with
 * -DBW_BASE_SG350H or tools/build.py --sg350h-base on another build. */
#ifndef BW_BASE_SG350H
#ifdef BW_TEST_BASE_SG350H
#define BW_BASE_SG350H BW_TEST_BASE_SG350H
#else
#define BW_BASE_SG350H "2ddcc300c1116a019e66a3cff88c836002dd6c26ed37f11cd2b26607c3656b39"
#endif
#endif
/* SG350H env: 512 KiB at 0x180000, SINGLE copy, CRC over the whole block, no
 * envver. It is not the 128 KiB D840N block and must never be repaired from
 * that template (that would erase 512 KiB of vendor variables). */
#define BW_ENV_SG350H_OFFSET 0x180000u
#define BW_ENV_SG350H_SIZE 0x80000u
/* SG350H stock (ZTE/STAR vendor) table for the 256 MiB SKU. Two independent
 * sources agree byte for byte: the vendor env mtdparts variable at
 * boot+0x180000 and /part@256 in the stock kernel0 FIT DTB.
 *   boot 2M@0x0            BTL + U-Boot + 512 KiB env
 *   kernel0 32M@0x200000   480B ZTE header + FIT(kernel + 6 DTBs), no rootfs
 *   kernel1 32M@0x2200000  second slot, same container format
 *   others 6M@0x4200000    BootImageNum tag @+0, ZXICVID @+0x580000
 *   parameter tags 4M@0x4800000
 *   usercfg 8M@0x4c00000
 *   middleware 4M@0x5400000
 *   wlan 4M@0x5800000
 *   phoneapp0 2M@0x5c00000
 *   phoneapp1 2M@0x5e00000
 *   osgi0 30M@0x6000000
 *   osgi1 30M@0x7e00000
 *   plugin_data 99M@0x9c00000
 *   GN25L95_datas 1M@0xff00000
 * The stock and ZWRT tables overlap physically: stock kernel0 occupies exactly
 * the ubiconcat0 range and stock usercfg..plugin_data cover ubiconcat1, so
 * flashing one layout overwrites the other's system area. boot, others,
 * parameter tags, kernel1 and GN25L95_datas are identical in both. The DTB
 * also carries a /part@128 sibling (7 partitions, 128 MiB SKU) that is not
 * validated; the 256 MiB table is selected by its "whole" reg size. */
#define BW_SG350H_STOCK_KERNEL0_OFFSET BW_SG350H_UBICONCAT0_OFFSET
#define BW_SG350H_STOCK_KERNEL0_SIZE 0x2000000u
#define BW_SG350H_STOCK_KERNEL1_OFFSET BW_SG350H_KERNEL1_OFFSET
#define BW_SG350H_STOCK_KERNEL1_SIZE 0x2000000u
#define BW_SG350H_STOCK_OTHERS_OFFSET BW_SG350H_OTHERS_OFFSET
#define BW_SG350H_STOCK_OTHERS_SIZE BW_SG350H_OTHERS_SIZE
#define BW_SG350H_STOCK_TAGS_OFFSET BW_SG350H_TAGS_OFFSET
#define BW_SG350H_STOCK_TAGS_SIZE BW_SG350H_TAGS_SIZE
#define BW_SG350H_STOCK_USERCFG_OFFSET 0x4c00000u
#define BW_SG350H_STOCK_USERCFG_SIZE 0x800000u
#define BW_SG350H_STOCK_MIDDLEWARE_OFFSET 0x5400000u
#define BW_SG350H_STOCK_MIDDLEWARE_SIZE 0x400000u
#define BW_SG350H_STOCK_WLAN_OFFSET 0x5800000u
#define BW_SG350H_STOCK_WLAN_SIZE 0x400000u
#define BW_SG350H_STOCK_PHONEAPP0_OFFSET 0x5c00000u
#define BW_SG350H_STOCK_PHONEAPP0_SIZE 0x200000u
#define BW_SG350H_STOCK_PHONEAPP1_OFFSET 0x5e00000u
#define BW_SG350H_STOCK_PHONEAPP1_SIZE 0x200000u
#define BW_SG350H_STOCK_OSGI0_OFFSET 0x6000000u
#define BW_SG350H_STOCK_OSGI0_SIZE 0x1e00000u
#define BW_SG350H_STOCK_OSGI1_OFFSET 0x7e00000u
#define BW_SG350H_STOCK_OSGI1_SIZE 0x1e00000u
#define BW_SG350H_STOCK_PLUGIN_OFFSET 0x9c00000u
#define BW_SG350H_STOCK_PLUGIN_SIZE 0x6300000u
#define BW_SG350H_STOCK_VID_OFFSET BW_SG350H_VID_OFFSET
#define BW_SG350H_STOCK_VID_SIZE BW_SG350H_VID_SIZE
/* Stock "whole" aggregate: not a real partition, never written. */
#define BW_SG350H_STOCK_WHOLE_SIZE 0x10000000u
/* Where bootweb itself lives: the unused tail of "others". The vendor only
 * writes a 120-byte tag block at +0 and the ZXICVID block at +0x580000, so a
 * 4 MiB window at +1 MiB is free in both layouts. Writing "others" must keep
 * this range intact or the running recovery image erases itself. */
#define BW_SG350H_BOOTWEB_OFFSET 0x4300000u
#define BW_SG350H_BOOTWEB_SIZE 0x400000u
/* The bootweb window is 4 MiB but the image is padded to 512 KiB (the length
 * bootcmd reads: `nand read ... 0x80000`), so ~230 KiB of it is 0xFF reserve.
 * Advanced mode may write anywhere inside the window, e.g. to burn a second
 * copy at 0x4500000; an address inside a block is snapped UP to the next
 * block's start. bootcmd still loads 0x4300000, so a write elsewhere does NOT
 * change what boots; the page says so before accepting a custom address. */
/* bw_self_upgrade() accepts a legacy uImage of at most 1 MiB payload; the
 * image is 512 KiB. */
#define BW_UPGRADE_MAX 0x100000u
#define BW_UPGRADE_HDR 64u /* legacy uImage header size */
/* Per-layout platform constants. D840N V13 is boot/bootweb/kernel/dtb/ubi with
 * the boot partition read-only, so the fingerprint window is stage2 (V13
 * content) and nothing below the kernel partition may be written. F7005MV3 is
 * u-boot/env/others/bootweb/kernel/ubi where U-Boot and the vendor stage2
 * window no longer exist under our feet, so the installed-code fingerprint is
 * the first read-only erase block and the partition DTB lives at
 * kernel+0xF00000. SG350H (ZWRT) also uses the first read-only erase block but
 * stores its DTB inside the kernel1 FIT, so dtb_offset is 0; the U-Boot code
 * region is locked by protected_regions() while the env block stays writable
 * (bootcmd changes), and its root is not a single span (see
 * BW_SG350H_UBICONCAT*). */
struct bw_layout_info {
    uint32_t layout;
    uint32_t base_offset, base_size; /* installed-code fingerprint window */
    const char *base_sha256;
    uint32_t dtb_offset;             /* where the installed partition DTB is */
    uint32_t write_floor;            /* no write span may start below this */
    uint32_t root_offset, root_capacity;
    uint32_t factory_offset, factory_size; /* 0 = layout has no factory part */
    const char *board;               /* CONTROL/package directory board id */
    const char *model;               /* human-readable model shown by the page */
    const char *fdt_board;           /* required root compatible */
    const char *root_name;           /* filesystem image member/span name */
    const char *const *devices;      /* required metadata supported_devices,
                                      * each must appear exactly once */
};
BW_API const struct bw_layout_info *bw_layout_info(uint32_t layout);
BW_API const char *bw_layout_base(uint32_t layout);
enum bw_kind { BW_SYSTEM = 1, BW_UBOOT = 2 };
enum bw_state { BW_IDLE, BW_RECEIVING, BW_VALIDATING, BW_READY, BW_QUEUED,
                BW_WRITING, BW_SUCCESS, BW_FAILED, BW_CANCELLED };
/* Restorable units for the SG350H layouts (layout 2/3 only). "env" is not a
 * DT partition but the single writable sub-range of boot (bootcmd changes).
 * BW_PART_RAW_ADDR marks units read at FIXED offsets (BTL/U-Boot code at the
 * front of boot, the others tag block, the optical calibration data in vid):
 * a compacted restore would move that content, so only padbad is accepted
 * there. The kernel slots are not marked -- U-Boot reads them with
 * nand_read_skip_bad, i.e. it walks good blocks in order, so a compact dump is
 * restored compactly and reassembles correctly. */
#define BW_PART_RAW_ADDR 1u
struct bw_partition {
    const char *name;
    uint32_t offset, size, flags;
};
BW_API const struct bw_partition *bw_partitions(uint32_t layout, unsigned *count);
/* Restore mode for a raw partition backup. AUTO picks by size (below). */
#define BW_RESTORE_AUTO 0u
#define BW_RESTORE_PADBAD 1u /* bad blocks padded in-place: file is partition-sized */
#define BW_RESTORE_SKIPBAD 2u /* bad blocks skipped: file is compacted */
/* Whole-partition dump that also carries the per-page spare area, as written by
 * `nanddump --oob`: `(page+OOB)` bytes per page for every page of the partition.
 * The spare is read for one thing only -- the factory bad-block marker in its
 * first byte -- and is never written back: data goes through the normal
 * page-write path, so the driver computes ECC and sets the marker itself. */
#define BW_RESTORE_OOB 3u
struct bw_span {
    uint32_t offset, capacity;
    uint64_t data_offset, length;
    char name[16], sha256[65];
};
struct bw_result {
    uint32_t kind, layout, count;
    uint64_t package_bytes;
    char package_sha256[65];
    struct bw_span writes[3];
    /* A stock sysupgrade.bin carries a raw squashfs "root". When this flag is
     * set, bw_execute() streams the generated rootfs.ubi PEB by PEB while
     * writing; no second full image is held in RAM. */
    uint32_t root_generated, reserved0;
    uint64_t root_source_offset, root_source_length;
    /* Raw partition restore only: the resolved BW_RESTORE_* mode. */
    uint32_t restore_mode;
    /* Raw partition restore only: bad blocks inside the target span that were
     * never written (left with their old content). 0 means every block was
     * programmed; for skipbad this is simply the partition's bad-block count. */
    uint32_t restore_skipped;
    /* Bad blocks the target span holds on THIS unit, counted before the write
     * (skipbad: so the page can warn that the compacted image no longer fits
     * and will stop at the partition end). Equal to restore_skipped once the
     * restore has run. */
    uint32_t restore_bad;
    /* BW_RESTORE_OOB only: spare bytes per page the IMAGE carries. 0 for every
     * other mode. Pages are (BW_PAGE_SIZE + restore_oob) apart. The chip's own
     * spare size is a different number: validation only accepts a dump whose
     * stride matches the part in the socket (see bw_restore_validate). */
    uint32_t restore_oob;
    /* Byte offset inside the partition this upload covers (0 = from its start).
     * A whole-flash dump split in the browser arrives as a series of these
     * chunks; the executor writes and erases exactly [offset, offset+span) and
     * leaves every other block of the partition untouched. */
    uint32_t restore_offset;
    /* skipbad only: bytes of the compacted image that found no good block
     * because the partition has MORE bad blocks than when it was dumped. Such
     * a restore stops at the partition end instead of running past it; this is
     * the tail that was not written, and restore_truncated_ff says whether all
     * of it was 0xFF padding (harmless) or real data (the partition is
     * incomplete). Both 0 for every other mode. */
    uint32_t restore_truncated, restore_truncated_ff;
    /* Bytes of 0xFF the plan appends to the last block: non-zero only when
     * validation accepted a file that ends part-way into an erase block
     * (pad_tail). The executor erases the whole block, programs the file bytes
     * and leaves the rest erased, so the tail reads back as this padding. */
    uint32_t restore_pad;
    /* Whole-flash range restore (as opposed to a named partition). writes[0]
     * already carries the ABSOLUTE flash address in offset and the byte length
     * in capacity; restore_offset is that same address and is NOT a partition
     * relative offset. The executor skips the partition-name lookup and works
     * directly on [offset, offset+capacity), still gated by allowed(). */
    uint32_t restore_range;
};
/* Absolute, block-aligned ranges the running image refuses to touch (BTL /
 * U-Boot code, the live bootweb window). Used by the page to decide, per
 * partition, what a whole-flash dump may write, and by the executor as the
 * final gate. */
struct bw_range {uint32_t offset, size;};
BW_API unsigned bw_protected_ranges(uint32_t layout, struct bw_range *out, unsigned max);
/* 1 when every erase block of [offset, offset+size) passes the write policy. */
BW_API int bw_span_writable(uint32_t layout, uint32_t offset, uint32_t size);

/* All offsets below are physical NAND byte offsets. These are NOT raw/OOB
 * operations: read/write MUST use the verified vendor ECC path. Query bad
 * blocks before touching flash. Never substitute a shell command adapter. */
enum bw_caps {
    BW_CAP_RAM_NETWORK = 1u << 0,
    BW_CAP_ECC_BADBLOCK = 1u << 1,
    BW_CAP_RAM_BACKUP = 1u << 2,
    BW_CAP_SERIAL_RESCUE = 1u << 3,
    BW_CAP_BOOT_CONTAINER = 1u << 4,
    BW_CAP_NATIVE_LAYOUT = 1u << 5,
    /* D5: this phase installs kernel+dtb only. Root stays closed even when the
     * device build opens the RAM/ECC/backup gates. */
    BW_CAP_ROOT_WRITE = 1u << 7,
    /* Rewrite the 128 KiB U-Boot env at 0x180000 when its CRC/envver is broken.
     * Kept separate from bw_execute: that path audits 0x180000 as immutable. */
    BW_CAP_ENV_REPAIR = 1u << 8
};
#define BW_REQUIRED (BW_CAP_RAM_NETWORK | BW_CAP_ECC_BADBLOCK | BW_CAP_RAM_BACKUP)
struct bw_port {
    void *context;
    uint32_t capabilities;
    int (*is_bad)(void *, uint32_t block); /* 0 good, 1 bad, <0 error */
    int (*read)(void *, uint32_t offset, void *dst, size_t len);
    int (*erase)(void *, uint32_t block); /* exactly one erase block */
    int (*write_page)(void *, uint32_t offset, const void *page);
    /* Mandatory for U-Boot tasks: target-specific BTL/container integrity,
     * loading length and executable layout check, not merely a SHA check. */
    int (*verify_boot)(void *, const void *stage2, size_t length);
    void (*watchdog)(void *);
    void (*progress)(void *, const char *phase, uint32_t done, uint32_t total);
    /* Spare bytes per 2 KiB page of the part in the socket: 64 for parallel
     * NAND, 128 for the SPI-NAND carrier. Read from the live mtd_info, never
     * from the image: an OOB backup must match THIS chip's stride. 0 = the
     * adapter could not report it (host tests); validation then probes both. */
    uint32_t oob_bytes;
};

BW_API void bw_sha256(const void *, size_t, char out[65]);
BW_API const char *bw_base_hash(void);
BW_API int bw_test_build(void);
BW_API uint32_t bw_crc32(const void *, size_t);
BW_API int bw_validate(const void *package, size_t length, const char *base_hash,
                       uint32_t layout, struct bw_result *, char error[BW_ERROR_SIZE]);
/* Revalidates the package, rereads the installed base, preflights ALL targets
 * before the first erase, and hashes readback. scratch >= BW_ERASE_SIZE.
 * ubi_work is only used when validation found a raw squashfs root; it must be
 * large enough for the generated layout+rootfs PEBs (about root size + 9%).
 * The generated stream is written through the same bad-block-skipping path. */
/* Bootweb self-upgrade (SG350H only). image is the legacy uImage produced by
 * tools/mk_sg350h_img.py (load/ep 0x93000000). The image is fully validated
 * (header/data CRC, load address, type), then written COMPACTLY: image block k
 * goes into the k-th good block from `target`, bad blocks are skipped, and the
 * readback walks the same good-block order -- exactly what nand_read_skip_bad
 * does for the bootcmd `nand read`. `target` is snapped down to its erase
 * block and the image must fit inside the 4 MiB bootweb window; the default is
 * BW_SG350H_BOOTWEB_OFFSET. The write itself never touches bootcmd: the page
 * may rewrite the chain separately (its offset is a parameter now), but only
 * after an explicit confirmation. There is no staging copy: a failed or
 * interrupted write leaves the target unusable and requires TTL + tftp
 * recovery (docs/INSTALL-SG350H.md). Requires a port with real erase/write_page
 * (the SG350H build needs --vendor-write). Never touches anything outside the
 * 4 MiB window. */
/* Header-only validation of a self-upgrade uImage (no flash, no port). */
BW_API int bw_upgrade_validate(const void *image, size_t length, char error[BW_ERROR_SIZE]);
BW_API int bw_self_upgrade(const void *image, size_t length, uint32_t layout,
                           uint32_t target, const struct bw_port *, void *scratch,
                           size_t scratch_bytes, char error[BW_ERROR_SIZE]);
/* bw_execute_ex() install option (SG350H whole-system install only): ignore a
 * healthy volume table and rebuild ubi0 from a new layout volume. The operator
 * ticks this when the table itself is suspect (an interrupted install, a
 * half-written conversion); a normal upgrade keeps the table and rewrites only
 * the rootfs LEBs plus the used overlay blocks. */
#define BW_INSTALL_FORCE_REBUILD 1u
BW_API int bw_execute_ex(const void *, size_t, const char *base_hash, uint32_t layout,
                         uint32_t flags, const struct bw_port *, void *scratch,
                         size_t scratch_bytes, void *ubi_work, size_t ubi_work_bytes,
                         char error[BW_ERROR_SIZE]);
/* Same call with flags=0: every pre-existing caller keeps its behaviour. */
BW_API int bw_execute(const void *, size_t, const char *base_hash, uint32_t layout,
                      const struct bw_port *, void *scratch, size_t scratch_bytes,
                      void *ubi_work, size_t ubi_work_bytes,
                      char error[BW_ERROR_SIZE]);
/* Raw partition restore (SG350H layouts only). data is ONE partition backup;
 * the size decides the mode when mode==BW_RESTORE_AUTO:
 *   n == partition size            -> padbad (absolute offsets)
 *   n <  size and block-aligned    -> skipbad (compacted)
 *   n == pages*(page+spare)        -> oob (spare used as a bad-block map)
 * A manually chosen mode must match its own expected size. The partition must
 * exist in bw_partitions() for the layout. No device is contacted.
 *
 * pad_tail accepts an image that ends part-way into an erase block (a raw
 * firmware blob such as the 0x6ea800 kernel FIT is page-aligned but not block-
 * aligned). The tail block is erased and the file bytes programmed, so the
 * remainder reads back 0xFF; that is what restore_pad reports. Without
 * pad_tail such a size is refused, because the same shape also describes a
 * dump truncated mid-block, and padding THAT would zero real data.
 *
 * chip_oob is the spare size the NAND part in this unit reports (port
 * oob_bytes). The spare size belongs to the CHIP, not to the format: 64 B on
 * parallel NAND, 128 B on SPI-NAND. An OOB dump is only accepted when its
 * stride matches that part; a dump from a different carrier would put every
 * page at the wrong offset. chip_oob==0 (unknown geometry) falls back to
 * probing both sizes.
 *
 * offset/chunked split a whole-flash dump: the page slices it per partition
 * (and, above the upload buffer, per erase-block run) and posts each slice with
 * its byte offset inside the partition. chunked=1 relaxes padbad/oob to a
 * block-aligned sub-range, refuses skipbad (a compact dump cannot be split)
 * and leaves every block outside [offset, offset+span) untouched. */
BW_API int bw_restore_validate(const void *data, size_t length, uint32_t layout,
                               const char *partition, uint32_t mode,
                               uint32_t offset, int chunked, int pad_tail,
                               uint32_t chip_oob,
                               struct bw_result *, char error[BW_ERROR_SIZE]);
/* Whole-flash range restore: the upload names an ABSOLUTE flash address and
 * covers a contiguous byte range that may cross partition boundaries. This is
 * the wire-efficient form of a whole dump: the page sends two large slices
 * instead of one request per partition. address must be erase-block aligned;
 * the range [address, address+span) is checked with bw_span_writable() so it
 * can never touch the protected boot/env window or run past the flash.
 * Only padbad (in-place file blocks) and oob are accepted: a compacted
 * skipbad dump cannot be placed at absolute offsets. The resulting
 * result->restore_range=1 tells bw_restore_execute() to skip the partition
 * lookup and write the range directly. */
BW_API int bw_restore_validate_range(const void *data, size_t length,
                                     uint32_t layout, uint32_t address,
                                     uint32_t mode, int pad_tail,
                                     uint32_t chip_oob,
                                     struct bw_result *, char error[BW_ERROR_SIZE]);
/* Executes a validated restore: preflight bad bitmap over the partition, then
 * padbad writes file block i to partition offset + i. Bad blocks are skipped
 * only where the file block is entirely erased (the block was already bad when
 * the backup was taken), and the count lands in result->restore_skipped; a bad
 * block holding real data fails before the first erase. skipbad writes the
 * file compacted into the good blocks; if the partition has grown new bad
 * blocks the compacted stream runs out of slots, so it STOPS at the partition
 * end (never crosses into the next partition) and reports the unwritten tail
 * in restore_truncated. Readback is hashed per written block. */
BW_API int bw_restore_execute(const void *data, size_t length, uint32_t layout,
                              struct bw_result *, const struct bw_port *,
                              void *scratch, size_t scratch_bytes,
                              char error[BW_ERROR_SIZE]);

/* U-Boot env block at 0x180000 (128 KiB). Check is read-only; repair rewrites
 * the whole block from the built-in template, keeping a valid per-unit MAC or
 * minting one under f4:a2 from the device token. The F7005 keeps its env at
 * 0x280000 and has no envver marker, so it uses bw_env_check_at() with
 * require_envver=0 and is never repaired. */
#define BW_ENV_F7005_OFFSET 0x280000u
struct bw_env_status {
    uint32_t crc_ok, version_ok, needs_repair;
    uint32_t crc_stored, crc_calc;
    char ethaddr[18];
};
BW_API int bw_env_check(const struct bw_port *, void *scratch, size_t scratch_bytes,
                        struct bw_env_status *, char error[BW_ERROR_SIZE]);
BW_API int bw_env_check_at(const struct bw_port *, uint32_t offset, void *scratch,
                           size_t scratch_bytes, struct bw_env_status *,
                           int require_envver, char error[BW_ERROR_SIZE]);
/* 1 when the block is unreadable/broken, or the MAC is still the factory
 * sentinel: the boot entry gate then starts the service without a button. */
BW_API int bw_env_needs_service(const struct bw_port *, void *scratch, size_t scratch_bytes);
BW_API int bw_env_repair(const struct bw_port *, const char *token, void *scratch,
                         size_t scratch_bytes, char error[BW_ERROR_SIZE]);
/* SG350H-style env block: 512 KiB at 0x180000, CRC over the WHOLE block, no
 * envver, and a vendor variable set that must not be replaced by the D840N
 * template. Check/get only read; set rewrites ONE variable (bootcmd), keeps
 * every other variable byte for byte. All three follow U-Boot's bad-block
 * map: good erase blocks are compacted, a skipped block leaves a zero tail,
 * and the CRC covers the compacted image. set erases/writes only the first
 * good physical block (the second one when the leading block is bad), keeps
 * the other good blocks untouched, and reads back through the same map.
 * set needs 2*64 KiB of work; check/get need 64 KiB. */
/* Aliases, not a second pair of numbers: this is the same block the SG350H
 * partition table calls "env" (BW_ENV_SG350H_OFFSET/SIZE above). */
#define BW_ENV_SG350H_BLOCK_OFFSET BW_ENV_SG350H_OFFSET
#define BW_ENV_SG350H_BLOCK_SIZE   BW_ENV_SG350H_SIZE
#define BW_ENV_VALUE_MAX           1024u
BW_API int bw_env_check_block(const struct bw_port *, uint32_t offset, uint32_t size,
                              void *scratch, size_t scratch_bytes,
                              struct bw_env_status *, char error[BW_ERROR_SIZE]);
BW_API int bw_env_get(const struct bw_port *, uint32_t offset, uint32_t size,
                      const char *key, char *out, size_t out_bytes,
                      void *scratch, size_t scratch_bytes,
                      char error[BW_ERROR_SIZE]);
BW_API int bw_env_set(const struct bw_port *, uint32_t offset, uint32_t size,
                      const char *key, const char *value,
                      void *work, size_t work_bytes, char error[BW_ERROR_SIZE]);

/* Rebuild the ZWRT UBI device: erase ubiconcat0 and ubiconcat1 and write a
 * fresh empty UBI (EC headers on every good PEB, one layout volume at the head
 * of the concat range). The rootfs lives in kernel1 on ZWRT, so this clears
 * the overlay/volume state without touching the bootable image -- it is the
 * "reset" the vendor performs with ubiformat + ubimkvol rootfs_data.
 * Requires a port with erase/write_page; work >= 128 KiB; skipped receives the
 * number of bad PEBs left alone. */
BW_API int bw_ubi_reset(const struct bw_port *, uint32_t *skipped,
                        void *work, size_t work_bytes, char error[BW_ERROR_SIZE]);

/* One upload and task per bootweb instance; the caller serializes HTTP events.
 * The frozen upload buffer remains owned by the task through success/failure.
 * token is supplied by the transport (at least 128 random bits in the HTTP port).
 * A retry of the SAME confirm is idempotent, not a second flash operation. */
struct bw_task {
    uint32_t state, layout;
    /* Raw partition restore (SG350H): restore=1, mode BW_RESTORE_*, partition
     * name in partition[]. The ordinary package path keeps restore=0. */
    uint32_t restore, restore_mode;
    /* Chunked restore: byte offset inside the partition and whether the URL
     * carried that offset (chunked relaxes the size rules). restore_pad_tail
     * is the user's explicit "pad the last block with 0xFF" consent, parsed
     * from the "_pad" mode suffix; validation refuses an unaligned image
     * without it. */
    uint32_t restore_offset, restore_chunked, restore_pad_tail;
    /* Partition table this restore was posted against. 0 = the running layout.
     * The two SG350H tables overlap physically and share the same protected
     * ranges, so an operator may restore a stock-named partition on a ZWRT
     * unit (or the reverse); only those two ids are accepted as an override. */
    uint32_t restore_layout;
    /* 1 = this task targets an absolute flash range (/api/upload/whole/...),
     * validated by bw_restore_validate_range() rather than by partition name.
     * 0 = the ordinary named-partition restore or a package upload. */
    uint32_t restore_range;
    /* Package uploads only: BW_INSTALL_FORCE_REBUILD when the page asked for
     * "强制擦除重建". Set from the upload path on EVERY package upload, so a
     * previous forced job can never leak into this one; the restore and RAM
     * install paths ignore it. */
    uint32_t install_flags;
    /* Spare bytes per page of the part in the socket, copied from the port at
     * init. An OOB upload must use this stride; 0 keeps the 64/128 probe. */
    uint32_t chip_oob;
    char partition[16];
    uint64_t id;
    size_t expected, received, capacity;
    uint8_t *buffer;
    char token[65], base[65], error[BW_ERROR_SIZE];
    struct bw_result result;
};
BW_API int bw_task_init(struct bw_task *, void *buffer, size_t capacity,
                        const char *base, uint32_t layout, const char *token);
BW_API int bw_task_begin(struct bw_task *, size_t length, uint64_t id);
BW_API int bw_task_feed(struct bw_task *, const void *, size_t);
BW_API int bw_task_finish(struct bw_task *);
BW_API int bw_task_confirm(struct bw_task *, uint64_t id, const char *digest,
                           const char *token);
BW_API int bw_task_cancel(struct bw_task *, const char *token);
/* Returns a FINISHED restore task (success or failed) to idle so the next
 * slice of a whole-flash dump can be posted. Package tasks keep the "reboot
 * required" rule: replaying a validated image is exactly what must not happen. */
BW_API int bw_task_release(struct bw_task *);
BW_API int bw_task_run(struct bw_task *, const struct bw_port *, void *, size_t);

/* Header-only HTTP parser. Body bytes are fed separately, never interpreted as
 * headers. No chunked bodies, multipart, pipelining or keep-alive are accepted. */
struct bw_request {
    /* path holds "/api/upload/restore/[<table>/]<partition>/<mode>/<offset>",
     * the longest route: with an optional table prefix, a 15-byte name, the
     * "_pad" mode suffix and a 9-digit offset it reaches 62 characters. 96
     * keeps headroom so a longer name cannot silently truncate into a
     * path-level reject. */
    char method[8], path[96], token[65];
    char host[64], origin[96];
    uint64_t length;
};
BW_API int bw_http_parse(const void *header, size_t length, struct bw_request *,
                         char error[BW_ERROR_SIZE]);
struct bw_entry_io {
    void *context;
    int gpio_verified; /* only after physical press/release/polarity measurements */
    int (*pressed)(void *); /* normalized 0/1, negative means read failure */
    uint64_t (*milliseconds)(void *);
    void (*poll)(void *);
    /* Optional status indicator: 1 = on, 0 = off. NULL means none. Lets the
     * gate heartbeat while the key is held without this platform-neutral file
     * knowing which pin drives the lamp. */
    void (*led)(void *, int on);
};
/* 1 = continuously held for 3 seconds; 0 = normal boot; -1 = unverified/error.
 * No GPIO number or MMIO register is guessed or modified by this function. */
BW_API int bw_reset_entry(const struct bw_entry_io *);
#endif
