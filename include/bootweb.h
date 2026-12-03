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
/* Displayed on the recovery page and /api/state; bump for every test build. */
#define BW_VERSION "2026.12.01"
/* F7005MV3: no vendor stage2 window (secure boot owns 0x0..0x280000), UBI root
 * and a completely different partition table (layout 1). Kept as separate
 * constants so the D840N builds cannot drift. */
#define BW_BOARD_F7005 "zte_f7005mv3"
#define BW_FDT_F7005 "zte,f7005mv3"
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
/* Only two tables are supported. Counts below are DT nodes, not just writable
 * partitions: D840N has 5 usable partitions plus a read-only u-boot-env node
 * overlapping boot (6 nodes); F7005 has 7 usable partitions (u-boot,
 * u-boot-env, others, parameter tags, bootweb, kernel, ubi) plus the
 * "whole flash" aggregate node (8 nodes). Older D840N generations are intentionally
 * not recognised; such a unit must be re-flashed with the current table first. */
enum bw_layout { BW_LAYOUT_D840N = 0, BW_LAYOUT_F7005 = 1,
                 BW_LAYOUT_COUNT = 2 };
/* Per-layout platform constants. D840N V13 is boot/bootweb/kernel/dtb/ubi with
 * the boot partition read-only, so the fingerprint window is stage2 (V13
 * content) and nothing below the kernel partition may be written. F7005MV3 is
 * u-boot/env/others/bootweb/kernel/ubi where U-Boot and the vendor stage2
 * window no longer exist under our feet, so the installed-code fingerprint is
 * the first read-only erase block and the partition DTB lives at
 * kernel+0xF00000. */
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
};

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
     * write build opens the RAM/ECC/backup gates. */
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
BW_API int bw_execute(const void *, size_t, const char *base_hash, uint32_t layout,
                      const struct bw_port *, void *scratch, size_t scratch_bytes,
                      void *ubi_work, size_t ubi_work_bytes,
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

/* One upload and task per bootweb instance; the caller serializes HTTP events.
 * The frozen upload buffer remains owned by the task through success/failure.
 * token is supplied by the transport (at least 128 random bits in the HTTP port).
 * A retry of the SAME confirm is idempotent, not a second flash operation. */
struct bw_task {
    uint32_t state, layout;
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
BW_API int bw_task_run(struct bw_task *, const struct bw_port *, void *, size_t);

/* Header-only HTTP parser. Body bytes are fed separately, never interpreted as
 * headers. No chunked bodies, multipart, pipelining or keep-alive are accepted. */
struct bw_request {
    char method[8], path[32], token[65];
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
