/* SPDX-License-Identifier: GPL-2.0-only */
#include "internal.h"
/* Four tables.
 *
 * BW_LAYOUT_D840N (V13, docs/PARTITION-UBI-D840N-20261117.md §2):
 *   boot 2M@0x0 (layer2 + env; read-only after migration),
 *   bootweb 1M@0x200000, kernel 16M@0x300000, dtb 1M@0x1300000,
 *   ubi 236M@0x1400000 (squashfs rootfs + ubifs rootfs_data).
 * The write floor is the kernel partition: boot+bootweb hold nothing writable.
 * The root span carries the whole rootfs.ubi container, so writing it erases
 * all 236 MiB (factory-reset semantics).
 *
 * BW_LAYOUT_F7005:
 *   u-boot 3M@0x0 (env at 0x280000), others 2M@0x300000 (stock BootImageNum;
 *   bootweb lives in its last 256 KiB at 0x4C0000), parameter tags 2M@0x500000
 *   (stock optical-port data, never written), kernel 16M@0x700000,
 *   ubi 233M@0x1700000. This matches the third-party 5-partition table.
 * No factory partition: reset runs in userspace, so factory_size 0 makes the
 * service advertise can_factory_restore=false and the page hide those forms.
 * Secure boot validates 0x0..0x280000, so the fingerprint window is the first
 * read-only erase block and nothing may be written below the kernel.
 *
 * BW_LAYOUT_SG350H (ZWRT/ImmortalWrt star,sg350h):
 *   boot 2M@0x0 (BTL + U-Boot + 512 KiB env), ubiconcat0 32M@0x200000,
 *   kernel1 32M@0x2200000, others 6M@0x4200000, parameter tags 4M@0x4800000,
 *   ubiconcat1 179M@0x4C00000, GN25L95_datas 1M@0xFF00000.
 * ubi0 is concat(ubiconcat0, ubiconcat1), so there is no single contiguous
 * root span: root_capacity stays 0 and BW_SG350H_UBICONCAT* carry the halves.
 * This table is registered for recognition and FDT/package validation only;
 * the concat-aware writer does not exist yet, so package.c rejects layout 2
 * and bw_execute() refuses it outright.
 *
 * BW_LAYOUT_SG350H_STOCK (vendor firmware, root compatible "zte,133"):
 *   the 14-partition 256 MiB table measured from the stock env mtdparts and
 *   confirmed against /part@256 in the stock kernel0 DTB. It covers the same
 *   flash as layout 2 with different names, so both must be recognised: a unit
 *   still running the vendor firmware boots bootweb out of "others" and must
 *   be able to flash either layout. Also validation-only for now. */
static const char *const d840n_devices[] = {"skyworth,sk-d840n", "zte,133", 0};
static const char *const f7005_devices[] = {"zte,f7005mv3", 0};
static const char *const sg350h_devices[] = {"star,sg350h", 0};
static const char *const sg350h_stock_devices[] = {"zte,133", 0};
static const struct bw_layout_info table[BW_LAYOUT_COUNT] = {
    {BW_LAYOUT_D840N, BW_STAGE2_START, BW_STAGE2_SIZE, BW_BASE_V13,
     BW_DTB_D840N_OFFSET, BW_KERNEL_D840N_OFFSET,
     BW_UBI_D840N_OFFSET, BW_UBI_D840N_CAPACITY, 0, 0,
     BW_BOARD, "SK-D840N", "skyworth,sk-d840n", "rootfs.ubi",
     d840n_devices},
    {BW_LAYOUT_F7005, 0x0u, 0x20000u, BW_BASE_F7005,
     0u, 0x700000u, 0x1700000u, 0xe900000u, 0, 0,
     BW_BOARD_F7005, "F7005MV3", BW_FDT_F7005, "rootfs.ubi",
     f7005_devices},
    /* dtb_offset 0: the ZWRT DTB is carried inside the kernel1 FIT (FIT @
     * kernel1+0x1e0), there is no standalone DTB partition to probe. */
    {BW_LAYOUT_SG350H, BW_SG350H_BOOT_OFFSET, 0x20000u, BW_BASE_SG350H,
     /* write_floor 0: the env block at 0x180000 must stay writable (bootcmd
      * changes); the U-Boot code region is guarded by protected_regions(). */
     0u, 0u,
     BW_SG350H_UBICONCAT0_OFFSET, 0u, 0, 0,
     BW_BOARD_SG350H, "SG350H", BW_FDT_SG350H, "rootfs.ubi",
     sg350h_devices},
    /* Stock vendor table for the same hardware. The two layouts overlap
     * physically (stock kernel0 == ubiconcat0, stock usercfg..plugin_data ==
     * ubiconcat1), so this is an alternative target, not an addition.
     * dtb_offset 0: the stock DTB lives inside the kernel0 FIT.
     * write_floor 0: the operator decision for this board is that every
     * partition may be rewritten, including the BTL/U-Boot body and the env;
     * the only standing protection is the vendor boot loader region
     * 0x0..0x180000, enforced by protected_regions(). Root is not one span (the system is
     * spread over osgi0/osgi1/plugin_data), so root_capacity stays 0 and no
     * root writer exists yet. */
    {BW_LAYOUT_SG350H_STOCK, BW_SG350H_BOOT_OFFSET, 0x20000u, BW_BASE_SG350H,
     0u, 0u, BW_SG350H_STOCK_KERNEL0_OFFSET, 0u, 0, 0,
     BW_BOARD_SG350H, "SG350H (stock)", BW_FDT_SG350H_STOCK, "rootfs.ubi",
     sg350h_stock_devices},
};
const struct bw_layout_info *bw_layout_info(uint32_t layout) {
    return layout < BW_LAYOUT_COUNT ? &table[layout] : 0;
}
/* Restorable units for the raw partition restore path (layout 2/3 only).
 * The dump format picks the write mode: a partition-sized backup goes padbad
 * (file block i at partition offset i), a compact one goes skipbad (file block
 * k into the k-th good block). Either way the partition ends up holding the
 * dump again; mixing the two would desynchronise the stream, so the size table
 * decides and a manually chosen mode must match its own size.
 * BW_PART_RAW_ADDR marks units whose reader uses FIXED offsets: the BTL /
 * U-Boot code at the front of boot, the others tag and ZXICVID block, the
 * parameter tags block, the optical calibration in vid (field note in the
 * SG350H backup manual: boot / kernel / parameter_tags are offset sensitive). A compacted write would move that content away
 * from where the reader looks, so those restores must be padbad.
 * The kernel slots are deliberately NOT marked: U-Boot reads them through
 * nand_read_skip_bad (`nand read`), which walks the good blocks in order, so a
 * compact write is exactly what reassembles a slot whose bad block sits inside
 * the image -- and a compact dump can only be rebuilt compactly.
 * Padbad tolerates bad blocks either way: each one costs only its own erase
 * block, and the blocks after it stay at their original offsets (a factory bad
 * block inside kernel1 does not make the slot unrestorable).
 * "env" is not a DT partition: it is the writable 512 KiB sub-range of boot
 * and the main reason to restore anything in the boot partition at all
 * (bootcmd changes). Restoring "others" also rewrites 0x4300000, where this
 * very service lives on flash: the code runs from RAM, so the write is safe,
 * but the next boot starts the restored bytes instead of bootweb -- see
 * docs/SAFETY-AND-FORMATS.md. Only the U-Boot code region 0x0..0x180000 is
 * refused by allowed() at execute time. */
static const struct bw_partition sg350h_parts[] = {
    {"boot", BW_SG350H_BOOT_OFFSET, BW_SG350H_BOOT_SIZE, BW_PART_RAW_ADDR},
    {"env", BW_ENV_SG350H_OFFSET, BW_ENV_SG350H_SIZE, 0},
    {"ubiconcat0", BW_SG350H_UBICONCAT0_OFFSET, BW_SG350H_UBICONCAT0_SIZE, 0},
    {"kernel1", BW_SG350H_KERNEL1_OFFSET, BW_SG350H_KERNEL1_SIZE, 0},
    {"others", BW_SG350H_OTHERS_OFFSET, BW_SG350H_OTHERS_SIZE, BW_PART_RAW_ADDR},
    {"tags", BW_SG350H_TAGS_OFFSET, BW_SG350H_TAGS_SIZE, BW_PART_RAW_ADDR},
    {"ubiconcat1", BW_SG350H_UBICONCAT1_OFFSET, BW_SG350H_UBICONCAT1_SIZE, 0},
    {"vid", BW_SG350H_VID_OFFSET, BW_SG350H_VID_SIZE, BW_PART_RAW_ADDR},
};
static const struct bw_partition sg350h_stock_parts[] = {
    {"boot", BW_SG350H_BOOT_OFFSET, BW_SG350H_BOOT_SIZE, BW_PART_RAW_ADDR},
    {"env", BW_ENV_SG350H_OFFSET, BW_ENV_SG350H_SIZE, 0},
    {"kernel0", BW_SG350H_STOCK_KERNEL0_OFFSET, BW_SG350H_STOCK_KERNEL0_SIZE, 0},
    {"kernel1", BW_SG350H_STOCK_KERNEL1_OFFSET, BW_SG350H_STOCK_KERNEL1_SIZE, 0},
    {"others", BW_SG350H_STOCK_OTHERS_OFFSET, BW_SG350H_STOCK_OTHERS_SIZE, BW_PART_RAW_ADDR},
    {"tags", BW_SG350H_STOCK_TAGS_OFFSET, BW_SG350H_STOCK_TAGS_SIZE, BW_PART_RAW_ADDR},
    {"usercfg", BW_SG350H_STOCK_USERCFG_OFFSET, BW_SG350H_STOCK_USERCFG_SIZE, 0},
    {"middleware", BW_SG350H_STOCK_MIDDLEWARE_OFFSET, BW_SG350H_STOCK_MIDDLEWARE_SIZE, 0},
    {"wlan", BW_SG350H_STOCK_WLAN_OFFSET, BW_SG350H_STOCK_WLAN_SIZE, 0},
    {"phoneapp0", BW_SG350H_STOCK_PHONEAPP0_OFFSET, BW_SG350H_STOCK_PHONEAPP0_SIZE, 0},
    {"phoneapp1", BW_SG350H_STOCK_PHONEAPP1_OFFSET, BW_SG350H_STOCK_PHONEAPP1_SIZE, 0},
    {"osgi0", BW_SG350H_STOCK_OSGI0_OFFSET, BW_SG350H_STOCK_OSGI0_SIZE, 0},
    {"osgi1", BW_SG350H_STOCK_OSGI1_OFFSET, BW_SG350H_STOCK_OSGI1_SIZE, 0},
    {"plugin", BW_SG350H_STOCK_PLUGIN_OFFSET, BW_SG350H_STOCK_PLUGIN_SIZE, 0},
    {"vid", BW_SG350H_STOCK_VID_OFFSET, BW_SG350H_STOCK_VID_SIZE, BW_PART_RAW_ADDR},
};
const struct bw_partition *bw_partitions(uint32_t layout, unsigned *count) {
    *count=0;
    if(layout==BW_LAYOUT_SG350H) {*count=8;return sg350h_parts;}
    if(layout==BW_LAYOUT_SG350H_STOCK) {*count=15;return sg350h_stock_parts;}
    return 0;
}
const char *bw_layout_base(uint32_t layout) {
    return layout < BW_LAYOUT_COUNT ? table[layout].base_sha256 : 0;
}
/* One F7005 image covers the two U-Boot builds seen in the field. The compiled
 * BW_BASE_F7005 is included as well so test builds and future per-board builds
 * keep working without a second table. */
static const char *const f7005_known_bases[] = {
    BW_BASE_F7005_N19, BW_BASE_F7005_N22, BW_BASE_F7005, 0
};
int bw_base_known(uint32_t layout, const char *base) {
    unsigned i;
    if (!base || !bw_hex64(base)) return 0;
    if (layout == BW_LAYOUT_F7005) {
        for (i = 0; f7005_known_bases[i]; i++)
            if (f7005_known_bases[i][0] && bw_string(base, f7005_known_bases[i]))
                return 1;
        return 0;
    }
    {
        const struct bw_layout_info *li = bw_layout_info(layout);
        return li && li->base_sha256[0] && bw_string(base, li->base_sha256);
    }
}
