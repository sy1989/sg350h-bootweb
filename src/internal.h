/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_INTERNAL_H
#define BW_INTERNAL_H
#include "bootweb.h"
/* SG350H vendor boot region 0x0..0x180000, one build-time policy value:
 *   0  locked (DEFAULT, the only build tools/build.py produces without an
 *      explicit opt-in): 0x0..0x180000 is protected, writes fail closed.
 *   1  U-Boot code open: only the BTL erase block 0x0..0x20000 stays
 *      protected. The boot loader body can be rewritten; a bad write there is
 *      still recoverable over TTL because the BTL is intact.
 *   2  whole region open: nothing below 0x180000 is protected. A bad write can
 *      take out the only on-flash writer and needs TTL recovery.
 * tools/build.py --allow-uboot-write [code|all] sets 1 or 2. flash.c (policy),
 * service.c (state report) and adapter/vendor_ram.c (write-window backstop)
 * all read this one value, so a build cannot half-unlock. */
#ifndef BW_UBOOT_WRITE_MODE
#define BW_UBOOT_WRITE_MODE 0
#endif
#if BW_UBOOT_WRITE_MODE < 0 || BW_UBOOT_WRITE_MODE > 2
#error "BW_UBOOT_WRITE_MODE must be 0 (locked), 1 (U-Boot code) or 2 (all)"
#endif
struct bw_hash { uint32_t h[8]; uint64_t bytes; uint8_t block[64]; size_t used; };
void bw_hash_init(struct bw_hash *);
void bw_hash_add(struct bw_hash *, const void *, size_t);
void bw_hash_end(struct bw_hash *, char out[65]);
void bw_zero(void *, size_t);
void bw_copy(void *, const void *, size_t);
int bw_equal(const void *, const void *, size_t);
int bw_string(const char *, const char *);
int bw_fail(char *, const char *);
uint32_t bw_be32(const uint8_t *);
uint32_t bw_le32(const uint8_t *);
uint32_t bw_crc32_linux(const void *, size_t);
uint32_t bw_crc32_ubi(const void *, size_t);
uint32_t bw_crc32_seed(uint32_t, const void *, size_t);
/* Build a complete PEB-aligned UBI stream from a raw squashfs root:
 * layout volume (rootfs static + empty rootfs_data dynamic) + rootfs PEBs.
 * The caller writes the stream through the ordinary bad-block-skipping path. */
size_t bw_ubi_length(size_t, uint32_t);
int bw_ubi_build(const void *, size_t, uint32_t, void *, size_t, size_t *,
                 char error[BW_ERROR_SIZE]);
/* Streaming variant: plan once, then emit one 128 KiB PEB at a time so the
 * device never needs a second copy of the whole UBI image in RAM. */
#define BW_UBI_VTBL_SIZE (128u * 172u)
/* Internal: lay down UBI headers on ONE range (used by bw_ubi_reset, and by
 * tests on a short range so the 211 MiB concat need not be simulated). */
BW_API int bw_ubi_format_range(const struct bw_port *, uint32_t offset, uint32_t size,
                        uint32_t image_seq, int with_layout, void *work,
                        size_t work_bytes, uint32_t *done, uint32_t total,
                        uint32_t *skipped, char error[BW_ERROR_SIZE]);
struct bw_ubi_plan {
    const uint8_t *root;
    size_t root_len;
    uint32_t image_seq, rootfs_pebs, data_pebs;
    uint8_t vtbl[BW_UBI_VTBL_SIZE];
};
int bw_ubi_plan_init(struct bw_ubi_plan *, const void *, size_t, uint32_t,
                     size_t *, char error[BW_ERROR_SIZE]);
/* `reserve` is the number of good PEBs deliberately left free. SG350H passes
 * its measured bad-block count (usually 0) so rootfs_data takes every
 * remaining good PEB and preinit never sees avail_eraseblocks >= 32. */
int bw_ubi_plan_init_ex(struct bw_ubi_plan *, const void *, size_t, uint32_t,
                        uint32_t reserve, size_t *, char error[BW_ERROR_SIZE]);
void bw_ubi_plan_peb(const struct bw_ubi_plan *, uint32_t, void *);
/* SG350H whole-system install: writes ubi0 across ubiconcat0/ubiconcat1 and
 * kernel1 last. r->writes[0] is the raw squashfs root (root_generated=1),
 * r->writes[1] is the pure-FIT kernel1 slot. Reuses an existing volume table
 * (replacing only rootfs and dropping the overlay's mapped blocks) when the new
 * rootfs fits; otherwise rebuilds layout + rootfs + rootfs_data and writes an
 * EC header to every remaining good PEB. `flags` may carry
 * BW_INSTALL_FORCE_REBUILD, which skips the reuse and always rebuilds. */
int bw_sg350h_install(const void *, size_t, const struct bw_result *, uint32_t flags,
                      const struct bw_port *, void *, size_t,
                      char error[BW_ERROR_SIZE]);
/* "清空配置": drop every mapped rootfs_data LEB (and any fastmap PEB) by erasing
 * those PEBs and leaving a bare EC header, exactly what factoryreset costs the
 * overlay. rootfs, the volume table, kernel1 and every free PEB stay as they
 * are, so this never rebuilds UBI. *dropped is the number of freed PEBs. */
BW_API int bw_sg350h_clear_overlay(const struct bw_port *, void *work, size_t work_bytes,
                            uint32_t *dropped, char error[BW_ERROR_SIZE]);
/* Kernel-equivalent structural audit of ubi0 exactly as it lies on the flash,
 * read-only. Mirrors what the attach code enforces (validate_ec_hdr,
 * validate_vid_hdr, check_av) plus the LEB coverage a static rootfs needs to
 * mount, so an operator without TTL can read out over /api/audit what the
 * kernel will dislike about the current image. why is 0 when nothing objects. */
struct bw_ubi_audit {
    int layouts, seq_match;
    uint32_t image_seq;
    int vtbl_ok, rootfs_static, data_dynamic;
    uint32_t rootfs_pebs, data_pebs, good_pebs;
    uint32_t layout_pebs, rootfs_found, overlay_found, free_pebs;
    uint32_t no_ec, ec_bad, seq_bad, vid_bad, alien, unread;
    uint32_t rootfs_dups, rootfs_stale, rootfs_holes, rootfs_highest;
    uint32_t rootfs_badsize;
    uint32_t used_ebs_min, used_ebs_max;
    const char *why;
};
BW_API int bw_sg350h_audit(const struct bw_port *, void *work, size_t work_bytes,
                           struct bw_ubi_audit *, char error[BW_ERROR_SIZE]);int bw_hex64(const char *);
/* True when base is in the known whitelist for this layout. F7005 accepts the
 * field U-Boot builds N19 and N22; other layouts keep the single build base. */
int bw_base_known(uint32_t layout, const char *base);
/* Package validation without the U-Boot fingerprint gate; runtime uses this
 * after the entry gate has already classified the installed base. */
int bw_validate_runtime(const void *, size_t, uint32_t, struct bw_result *,
                        char error[BW_ERROR_SIZE]);
int bw_decimal(const uint8_t *, size_t, uint64_t *);
/* Single native instance only. Keeps Ethernet/watchdog serviced during large
 * CRC/hash operations; callback MUST NOT reenter the validator/writer. */
void bw_set_poll(void (*)(void *), void *);
void bw_poll(void);
int bw_json_metadata(const uint8_t *, size_t, uint32_t layout, char *);
int bw_fdt_layout(const uint8_t *, size_t, uint32_t, char *);
/* Container gate for a FIT (.itb) kernel member; verifies structure only. */
int bw_fit_check(const uint8_t *, size_t, char *);
int bw_fit_dtb(const uint8_t *, size_t, const uint8_t **, size_t *, char *);
/* Maps an installed partition DTB to its layout id; fails closed when the
 * table matches none of the supported layouts (D840N V13 / F7005MV3 / SG350H). */
int bw_fdt_detect(const uint8_t *, size_t, uint32_t *);
#endif
