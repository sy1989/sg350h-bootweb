/* SPDX-License-Identifier: GPL-2.0-only */
/* BW_UBOOT_WRITE_MODE (0 locked / 1 U-Boot code / 2 all) is defaulted in
 * internal.h. */
#include "internal.h"
static void kick(const struct bw_port *p) {if(p->watchdog)p->watchdog(p->context);}
static void progress(const struct bw_port *p,const char *s,uint32_t n,uint32_t total) {
    kick(p);if(p->progress)p->progress(p->context,s,n,total);
}
static int hash_flash(const struct bw_port *p,uint32_t off,uint32_t n,uint8_t *scratch,char hash[65]) {
    struct bw_hash s;bw_hash_init(&s);
    while(n) {
        uint32_t z=n>BW_ERASE_SIZE?BW_ERASE_SIZE:n;
        kick(p);if(p->read(p->context,off,scratch,z))return -1;
        bw_hash_add(&s,scratch,z);off+=z;n-=z;
    }
    bw_hash_end(&s,hash);return 0;
}
struct region {uint32_t offset,size;};
/* Everything that must survive a flash operation. SG350H has no contiguous
 * boot range: kernel1 sits between the two UBI concat halves, so the read-only
 * partitions are listed one by one (boot with BTL/U-Boot/env, others with the
 * BootImageNum tag and the ZXICVID selector, the vendor parameter store
 * (JFFS2-shaped records, holds SN/MAC and the optics tables) and the GN25L95
 * calibration block). */
static unsigned protected_regions(uint32_t layout,struct region r[4]) {
    if(layout==BW_LAYOUT_SG350H||layout==BW_LAYOUT_SG350H_STOCK) {
        /* SG350H write policy (2026-12-03, operator decision): the ONLY
         * standing protection is the vendor boot loader itself -- BTL +
         * u-boot.bin at 0x0..0x180000, bricking it loses the only on-flash
         * writer. Everything above it is writable: the 512 KiB env tail of
         * "boot" (where bootcmd lives), "others" including the running
         * bootweb window at 0x4300000, the parameter tags, the GN25L95
         * calibration block and every system partition.
         *
         * The recovery image window used to be protected so that bootweb could
         * not erase itself. Writing it is in fact safe: the service executes
         * from RAM at 0x93000000, so its flash copy is plain data. What it
         * costs is the page itself -- a whole-dump restore puts the backup's
         * bytes back at 0x4300000, and bootweb has to be reinstalled after
         * that. The bootcmd chain ends with the vendor command, so the unit
         * still starts instead of bricking.
         * A build may lift the U-Boot lock deliberately with
         * -DBW_UBOOT_WRITE_MODE=1 (code only, BTL still protected) or =2
         * (whole 0x0..0x180000 open), i.e. tools/build.py
         * --allow-uboot-write code|all. Mode 0 is the default and the only
         * build the repo produces unattended. */
        unsigned n=0;
#if BW_UBOOT_WRITE_MODE == 0
        r[n].offset=0;r[n].size=BW_ENV_SG350H_OFFSET;n++;
#elif BW_UBOOT_WRITE_MODE == 1
        r[n].offset=0;r[n].size=BW_SG350H_BTL_SIZE;n++;
#endif
        (void)n;
        return n;
    }
    r[0].offset=0;r[0].size=0x300000;
    return 1;
}
static int protected_hash(const struct bw_port *p,uint32_t layout,uint8_t *scratch,char out[4][65]) {
    struct region r[4];unsigned i,count=protected_regions(layout,r);
    for(i=0;i<count;i++)if(hash_flash(p,r[i].offset,r[i].size,scratch,out[i]))return -1;
    return 0;
}
static int allowed(const struct bw_span *s,uint32_t off,uint32_t n,const struct bw_layout_info *li) {
    struct region r[4];unsigned i,count;
    if(!n||off<s->offset||off>s->offset+s->capacity||n>s->offset+s->capacity-off)return 0;
    /* Defense in depth, independent of the validated target table. */
    if(off<li->write_floor||(uint64_t)off+n>BW_FLASH_SIZE)return 0;
    count=protected_regions(li->layout,r);
    for(i=0;i<count;i++)
        if(off<r[i].offset+r[i].size&&r[i].offset<off+n)return 0;
    return 1;
}
/* Public views of the same policy: the page needs them to decide, per
 * partition, what a whole-flash dump may write (and which blocks to skip)
 * before it posts anything. */
unsigned bw_protected_ranges(uint32_t layout,struct bw_range *out,unsigned max) {
    struct region r[4];unsigned i,count=protected_regions(layout,r);
    if(!out)return count;
    if(count>max)count=max;
    for(i=0;i<count;i++) {out[i].offset=r[i].offset;out[i].size=r[i].size;}
    return count;
}
int bw_span_writable(uint32_t layout,uint32_t offset,uint32_t size) {
    const struct bw_layout_info *li=bw_layout_info(layout);
    struct bw_span s;uint32_t off;
    if(!li||!size||size%BW_ERASE_SIZE||(uint64_t)offset+size>BW_FLASH_SIZE)return 0;
    s.offset=offset;s.capacity=size;
    for(off=offset;off<offset+size;off+=BW_ERASE_SIZE)
        if(!allowed(&s,off,BW_ERASE_SIZE,li))return 0;
    return 1;
}
/* --- bootweb self-upgrade (SG350H) ---------------------------------------- */
/* The running instance executes from RAM at 0x93000000, so its flash copy at
 * 0x4300000 is plain data and can be rewritten in place. That flash copy is a
 * complete legacy uImage -- the 64-byte header is part of what gets written,
 * because bootcmd boots it with `bootm`. Safety ordering:
 *   1. fully validate the uImage (header CRC, data CRC, load/ep, type);
 *   2. require `target` to be 128 KiB aligned and the whole image to fit
 *      inside the 4 MiB bootweb window;
 *   3. count good blocks over the window and place the image compactly: bad
 *      blocks are skipped on write, and the readback below walks the same
 *      good-block order, so both sides agree with U-Boot's `nand read`;
 *   4. write `target` once and readback-verify SHA256 over the slot footprint.
 * There is no staging copy: a failed/interrupted write leaves the target
 * unusable and requires TTL + tftp recovery (docs/INSTALL-SG350H.md). */
#define BW_UPGRADE_MAGIC 0x27051956u
#define BW_UPGRADE_LOAD  0x93000000u
static uint32_t upgrade_be32(const uint8_t *p) {
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|(uint32_t)p[3];
}
/* SHA256 of the slot footprint: image bytes then 0xFF padding up to the
 * block-aligned length the write path produces. */
static void upgrade_expect_sha(const uint8_t *d,size_t n,unsigned blocks,uint8_t *scratch,char sha[65]) {
    struct bw_hash h;unsigned b;
    /* The pad must be 0xFF, exactly what the erased NAND and the write path
     * produce for the partial tail block. */
    {unsigned j;for(j=0;j<BW_ERASE_SIZE;j++)scratch[j]=0xff;}
    bw_hash_init(&h);
    for(b=0;b<blocks;b++) {
        size_t off=b*(size_t)BW_ERASE_SIZE,z=n-off;
        if(z>BW_ERASE_SIZE)z=BW_ERASE_SIZE;
        bw_hash_add(&h,d+off,z);
        if(z<BW_ERASE_SIZE)bw_hash_add(&h,scratch,BW_ERASE_SIZE-z);
    }
    bw_hash_end(&h,sha);
}
/* Readback walks the SAME good-block order the write used, so a bad block
 * inside the window is skipped on both sides. That is exactly what U-Boot's
 * nand_read_skip_bad does for the bootcmd `nand read`, which is why a compact
 * slot survives factory bad blocks. The guard bound is the window's block
 * count: if a block turned bad mid-flight the loop must not run off the end. */
static int upgrade_slot_sha(const struct bw_port *p,uint32_t base,unsigned blocks,uint8_t *scratch,char sha[65]) {
    struct bw_hash h;unsigned placed=0,guard=0;uint32_t off=base;
    bw_hash_init(&h);
    while(placed<blocks&&guard++<BW_SG350H_BOOTWEB_SIZE/BW_ERASE_SIZE) {
        int b=p->is_bad(p->context,off);
        if(b<0)return -1;
        if(b){off+=BW_ERASE_SIZE;continue;}
        if(p->read(p->context,off,scratch,BW_ERASE_SIZE))return -1;
        bw_hash_add(&h,scratch,BW_ERASE_SIZE);
        placed++;off+=BW_ERASE_SIZE;
    }
    if(placed<blocks)return -1;
    bw_hash_end(&h,sha);return 0;
}
/* Compact (skipbad) write: image block k goes into the k-th GOOD block from
 * `base`, bad blocks are skipped rather than refused. bootcmd loads the slot
 * with a plain `nand read`, which also walks good blocks in order, so both
 * sides agree and the image is reassembled even with holes in the window. */
static int upgrade_slot_write(const struct bw_port *p,uint32_t base,const char *phase,
                              const uint8_t *d,size_t n,unsigned blocks,uint8_t *scratch) {
    unsigned placed=0,guard=0,page;uint32_t off=base;
    while(placed<blocks&&guard++<BW_SG350H_BOOTWEB_SIZE/BW_ERASE_SIZE) {
        size_t at;int b;
        kick(p);b=p->is_bad(p->context,off);
        if(b<0)return -1;
        if(b){off+=BW_ERASE_SIZE;continue;}
        at=(size_t)placed*BW_ERASE_SIZE;
        progress(p,phase,(uint32_t)at,(uint32_t)n);
        if(p->erase(p->context,off))return -1;
        for(page=0;page<BW_ERASE_SIZE;page+=BW_PAGE_SIZE) {
            size_t o=at+page,z=o<n?n-o:0;
            if(z>BW_PAGE_SIZE)z=BW_PAGE_SIZE;
            /* Full pages go straight from the RAM image; the partial tail
             * page of the last block is padded with 0xFF, exactly like the
             * erase fill, so the readback hash matches the expectation. */
            if(z==BW_PAGE_SIZE) {
                if(p->write_page(p->context,off+page,d+o))return -1;
            } else {
                unsigned j;for(j=0;j<BW_PAGE_SIZE;j++)scratch[j]=0xff;
                bw_copy(scratch,d+o,z);
                if(p->write_page(p->context,off+page,scratch))return -1;
            }
        }
        placed++;off+=BW_ERASE_SIZE;
        progress(p,phase,(uint32_t)(placed*BW_ERASE_SIZE),(uint32_t)n);
    }
    return placed==blocks?0:-1;
}
int bw_upgrade_validate(const void *image,size_t n,char error[BW_ERROR_SIZE]) {
    const uint8_t *d=image;
    if(!error)return -1;error[0]=0;
    if(n<BW_UPGRADE_HDR+1||n>BW_UPGRADE_HDR+(size_t)BW_UPGRADE_MAX)
        return bw_fail(error,"bootweb image length invalid");
    if(upgrade_be32(d)!=BW_UPGRADE_MAGIC)return bw_fail(error,"not a legacy uImage");
    {uint8_t hdr[BW_UPGRADE_HDR];uint32_t hcrc;
     bw_copy(hdr,d,BW_UPGRADE_HDR);hcrc=upgrade_be32(hdr+4);bw_zero(hdr+4,4);
     if(bw_crc32(hdr,BW_UPGRADE_HDR)!=hcrc)return bw_fail(error,"uImage header CRC mismatch");}
    if(upgrade_be32(d+12)!=n-BW_UPGRADE_HDR)return bw_fail(error,"uImage size field mismatch");
    if(upgrade_be32(d+16)!=BW_UPGRADE_LOAD||upgrade_be32(d+20)!=BW_UPGRADE_LOAD)
        return bw_fail(error,"uImage load/entry is not 0x93000000");
    if(d[0x1c]!=0x11u||d[0x1d]!=0x16u||d[0x1e]!=0x01u||d[0x1f]!=0x00u)
        return bw_fail(error,"uImage is not a bare arm64 standalone image");
    if(upgrade_be32(d+24)!=bw_crc32(d+BW_UPGRADE_HDR,n-BW_UPGRADE_HDR))
        return bw_fail(error,"uImage data CRC mismatch");
    return 0;
}
int bw_self_upgrade(const void *image,size_t n,uint32_t layout,uint32_t target,
                    const struct bw_port *p,void *scratch,size_t scratch_bytes,
                    char error[BW_ERROR_SIZE]) {
    const uint8_t *d=image;
    unsigned blocks;
    uint8_t *s8=scratch;char expect[65],installed[65];
    uint32_t window_end=BW_SG350H_BOOTWEB_OFFSET+BW_SG350H_BOOTWEB_SIZE;
    if(!error)return -1;error[0]=0;
    if(layout!=BW_LAYOUT_SG350H&&layout!=BW_LAYOUT_SG350H_STOCK)
        return bw_fail(error,"self-upgrade requires the SG350H layout");
    if(!p||!p->is_bad||!p->read||!p->erase||!p->write_page||!scratch||
       scratch_bytes<BW_ERASE_SIZE)
        return bw_fail(error,"incomplete verified NAND adapter/scratch");
    if((p->capabilities&BW_REQUIRED)!=BW_REQUIRED)
        return bw_fail(error,"RAM/network/ECC/backup evidence gates are locked");
    if(bw_upgrade_validate(image,n,error))return -1;
    /* Target: the erase unit is the block, so an address inside a block means
     * that block's END, i.e. the NEXT block start -- the page shows the same
     * value, so what is displayed is what gets written. Only the window edges
     * are hard limits. `0x4700000` is still inside `others` (`tags` starts at
     * 0x4800000), and arithmetic is done in 64-bit then range-checked. */
    {uint64_t up=((uint64_t)target+BW_ERASE_SIZE-1)/BW_ERASE_SIZE*BW_ERASE_SIZE;
     if(up>0xffffffffu)
         return bw_fail(error,"upgrade target outside the 4 MiB bootweb window");
     target=(uint32_t)up;}
    if(target<BW_SG350H_BOOTWEB_OFFSET||(uint64_t)target+BW_ERASE_SIZE>window_end)
        return bw_fail(error,"upgrade target outside the 4 MiB bootweb window");
    /* The slot holds the WHOLE uImage, header included: bootcmd is
     * `nand read ... ; bootm 0x93000000`, and bootm refuses anything whose
     * first 64 bytes are not a valid legacy header (magic 0x27051956).
     * Writing the bare payload starts the slot with code bytes instead, so
     * bootm reports "Bad Magic Number" and the third bootcmd word (`zxboot`)
     * takes over -- the window never opens. Block count therefore covers
     * header + payload. */
    blocks=(unsigned)((n+BW_ERASE_SIZE-1)/BW_ERASE_SIZE);
    if((uint64_t)target+(uint64_t)blocks*BW_ERASE_SIZE>window_end)
        return bw_fail(error,"bootweb image exceeds the 4 MiB window from this target");
    /* Compact placement needs `blocks` good blocks between target and the
     * window end; bad blocks are skipped, not refused. When the window runs
     * out of good blocks the fix is another address (or a smaller image), so
     * say that instead of pointing at TTL + tftp. */
    {unsigned good=0;uint32_t off=target;
     for(; (uint64_t)off+BW_ERASE_SIZE<=window_end; off+=BW_ERASE_SIZE) {
         int b;kick(p);b=p->is_bad(p->context,off);
         if(b<0)return bw_fail(error,"bad-block query failed");
         if(!b)good++;
     }
     if(good<blocks)
         return bw_fail(error,"not enough good blocks for this image in the bootweb window; choose a lower 128 KiB aligned address");}
    upgrade_expect_sha(d,n,blocks,s8,expect);
    if(upgrade_slot_write(p,target,"upgrade-install",d,n,blocks,s8)||
       upgrade_slot_sha(p,target,blocks,s8,installed))
        return bw_fail(error,"write/readback failed; use TTL + tftp recovery");
    if(!bw_equal(installed,expect,65))
        return bw_fail(error,"readback SHA256 mismatch; use TTL + tftp recovery");
    progress(p,"complete",1,1);
    return 0;
}
int bw_execute_ex(const void *v,size_t n,const char *base,uint32_t layout,uint32_t flags,
                  const struct bw_port *p,void *work,size_t work_bytes,
                  void *ubi_work,size_t ubi_work_bytes,
                  char error[BW_ERROR_SIZE]) {
    const uint8_t *data=v;uint8_t *scratch=work,bad[BW_FLASH_SIZE/BW_ERASE_SIZE];
    struct bw_result r;char before[4][65]={{0}},after[4][65]={{0}},actual[65];
    char generated_sha[65]={0};struct bw_ubi_plan ubi_plan;unsigned i;
    const struct bw_layout_info *li=bw_layout_info(layout);
    (void)ubi_work;(void)ubi_work_bytes;
    if(!error)return -1;error[0]=0;
    if(!p||!scratch||work_bytes<BW_ERASE_SIZE||!p->is_bad||!p->read||!p->erase||!p->write_page)
        return bw_fail(error,"incomplete verified NAND adapter/scratch");
    if((p->capabilities&BW_REQUIRED)!=BW_REQUIRED)return bw_fail(error,"RAM/network/ECC/backup evidence gates are locked");
    if(!li)return bw_fail(error,"unsupported partition layout id");
    /* Layout 2 is recognised (partition table, FDT gate, package validation)
     * but has no writer yet: its root is concat(ubiconcat0,ubiconcat1), which
     * needs a PEB mapper across two physical ranges separated by kernel1. */
    /* SG350H whole-system install: ubi0 is split by kernel1, so the generic
     * span loop cannot describe it. bw_sg350h_install owns the PEB mapping,
     * reuses an existing volume table when it can, and follows the official
     * sysupgrade order: kernel1 first, then ubi0 (readback verifies ubi0). */
    if(layout==BW_LAYOUT_SG350H) {
        if(!(p->capabilities&BW_CAP_NATIVE_LAYOUT))
            return bw_fail(error,"native layout gate is locked");
        if(bw_validate_runtime(data,n,layout,&r,error))return -1;
        return bw_sg350h_install(data,n,&r,flags,p,work,work_bytes,error);
    }
    if(layout==BW_LAYOUT_SG350H_STOCK) {
        /* The vendor table only accepts the RAM-image case: one kernel0 slot,
         * no root member, ubi0 untouched. Everything else (the 14-partition
         * restore) still has no writer. */
        if(!(p->capabilities&BW_CAP_NATIVE_LAYOUT))
            return bw_fail(error,"native layout gate is locked");
        if(bw_validate_runtime(data,n,layout,&r,error))return -1;
        if(r.count==1&&!r.root_generated&&
           bw_string(r.writes[0].name,"kernel0"))
            return bw_sg350h_install(data,n,&r,flags,p,work,work_bytes,error);
        return bw_fail(error,"SG350H vendor layout is validation-only; the 14-partition restore writer is not implemented");
    }
    if(!(p->capabilities&BW_CAP_NATIVE_LAYOUT))
        return bw_fail(error,"native layout gate is locked");
    if(bw_validate_runtime(data,n,layout,&r,error))return -1;
    if(r.root_generated) {
        size_t generated=0;
        /* The UBI stream is generated PEB by PEB during the write phase; the
         * root stays in the upload buffer and no second full image is needed,
         * so the package limit is the upload buffer itself. */
        if(bw_ubi_plan_init(&ubi_plan,data+r.root_source_offset,
                            (size_t)r.root_source_length,
                            li->root_capacity/BW_ERASE_SIZE,&generated,error))return -1;
        if(generated>li->root_capacity)return bw_fail(error,"generated UBI exceeds root partition");
        r.writes[0].data_offset=0;r.writes[0].length=generated;
    }
    if(r.kind==BW_UBOOT&&(p->capabilities&(BW_CAP_SERIAL_RESCUE|BW_CAP_BOOT_CONTAINER))!=
       (BW_CAP_SERIAL_RESCUE|BW_CAP_BOOT_CONTAINER))return bw_fail(error,"serial rescue/vendor boot-container gates are locked");
    if(r.kind==BW_UBOOT&&(!p->verify_boot||p->verify_boot(p->context,data+r.writes[0].data_offset,(size_t)r.writes[0].length)))
        return bw_fail(error,"target U-Boot BTL/container verification is missing/failed");
    progress(p,"preflight",0,r.count);
    /* The web client and CONTROL cannot choose this fingerprint. */
    if(hash_flash(p,li->base_offset,li->base_size,scratch,actual)||!bw_string(actual,base))
        return bw_fail(error,"installed code fingerprint differs from adapted base");
    if(protected_hash(p,layout,scratch,before))return bw_fail(error,"cannot snapshot protected regions with ECC");
    bw_zero(bad,sizeof(bad));
    /* ALL images must fit the available GOOD blocks before ANY erase. */
    for(i=0;i<r.count;i++) {
        const struct bw_span *s=&r.writes[i];uint32_t off,available=0;
        if(s->offset==li->root_offset&&!(p->capabilities&BW_CAP_ROOT_WRITE))
            return bw_fail(error,"root partition writes are disabled for this phase");
        if(!allowed(s,s->offset,s->capacity,li))return bw_fail(error,"protected/overflowing target rejected");
        for(off=s->offset;off<s->offset+s->capacity;off+=BW_ERASE_SIZE) {
            int b;kick(p);b=p->is_bad(p->context,off);
            if(b<0||b>1)return bw_fail(error,"bad-block query failed");
            bad[off/BW_ERASE_SIZE]=(uint8_t)b;if(!b)available+=BW_ERASE_SIZE;
        }
        if(s->length>available)return bw_fail(error,"not enough good NAND blocks in fixed partition");
    }
    for(i=0;i<r.count;i++) {
        const struct bw_span *s=&r.writes[i];uint32_t off,page;size_t done=0;struct bw_hash h;
        int stream=(i==0&&r.root_generated);
        const char *expect=s->sha256;
        progress(p,"erase",0,s->capacity);
        for(off=s->offset;off<s->offset+s->capacity;off+=BW_ERASE_SIZE) {
            if(!bad[off/BW_ERASE_SIZE]) {
                if(!allowed(s,off,BW_ERASE_SIZE,li)||p->erase(p->context,off)) {
                    bw_fail(error,"NAND erase failed; no automatic retry/success");goto audit;
                }
            }
            progress(p,"erase",off-s->offset+BW_ERASE_SIZE,s->capacity);
        }
        progress(p,"write",0,(uint32_t)s->length);
        if(stream)bw_hash_init(&h); /* expected digest of the generated stream */
        for(off=s->offset;off<s->offset+s->capacity&&done<s->length;off+=BW_ERASE_SIZE) {
            if(bad[off/BW_ERASE_SIZE])continue;
            if(stream) {
                bw_ubi_plan_peb(&ubi_plan,(uint32_t)(done/BW_ERASE_SIZE),scratch);
                bw_hash_add(&h,scratch,BW_ERASE_SIZE);
            }
            for(page=0;page<BW_ERASE_SIZE&&done<s->length;page+=BW_PAGE_SIZE) {
                size_t z=(size_t)s->length-done,j;const uint8_t *src;
                if(z>BW_PAGE_SIZE)z=BW_PAGE_SIZE;
                if(stream)src=scratch+page;
                else {
                    for(j=0;j<BW_PAGE_SIZE;j++)scratch[j]=0xff;
                    bw_copy(scratch,data+s->data_offset+done,z);src=scratch;
                }
                kick(p);
                if(!allowed(s,off+page,BW_PAGE_SIZE,li)||p->write_page(p->context,off+page,src)) {
                    bw_fail(error,"NAND page write failed; manual recovery required");goto audit;
                }
                done+=z;
            }
            progress(p,"write",(uint32_t)done,(uint32_t)s->length);
        }
        if(stream) {bw_hash_end(&h,generated_sha);expect=generated_sha;}
        bw_hash_init(&h);done=0;
        for(off=s->offset;off<s->offset+s->capacity&&done<s->length;off+=BW_ERASE_SIZE) {
            size_t z=(size_t)s->length-done;if(z>BW_ERASE_SIZE)z=BW_ERASE_SIZE;
            if(bad[off/BW_ERASE_SIZE])continue;kick(p);
            if(p->read(p->context,off,scratch,z)) {bw_fail(error,"NAND readback/ECC failed");goto audit;}
            bw_hash_add(&h,scratch,z);done+=z;
            progress(p,"verify",(uint32_t)done,(uint32_t)s->length);
        }
        bw_hash_end(&h,actual);
        if(!bw_string(actual,expect)) {bw_fail(error,"NAND readback SHA256 mismatch");goto audit;}
    }
audit:
    /* Attempt this even after an erase/write/readback error. A failed update
     * must not silently skip the protected-region check. No further writes. */
    if(protected_hash(p,layout,scratch,after)||!bw_equal(before,after,sizeof(before)))
        return bw_fail(error,"protected region hash changed/read failed; NOT success");
    if(error[0])return -1;
    progress(p,"complete",r.count,r.count);return 0;
}
/* --- raw single-partition restore (SG350H layouts) ------------------------- */
static int all_ff(const uint8_t *p,size_t n) {while(n--)if(*p++!=0xff)return 0;return 1;}
/* Data bytes of one block, either contiguous (128 KiB) or interleaved with the
 * spare area as an OOB dump stores them. */
static int block_ff(const uint8_t *p,size_t stride,unsigned oob) {
    unsigned i;
    if(!oob)return all_ff(p,BW_ERASE_SIZE);
    for(i=0;i<BW_ERASE_SIZE;i+=BW_PAGE_SIZE)
        if(!all_ff(p+(size_t)(i/BW_PAGE_SIZE)*stride,BW_PAGE_SIZE))return 0;
    return 1;
}
static int name_is(const char *a,const char *b) {
    size_t i=0;while(a[i]&&b[i])i++;return a[i]==0&&b[i]==0&&bw_equal(a,b,i);
}
int bw_restore_execute(const void *data,size_t n,uint32_t layout,struct bw_result *r,
                       const struct bw_port *p,void *work,size_t work_bytes,
                       char error[BW_ERROR_SIZE]) {
    const uint8_t *d=data;uint8_t *scratch=work;
    uint8_t bad[BW_FLASH_SIZE/BW_ERASE_SIZE],hw[BW_FLASH_SIZE/BW_ERASE_SIZE];
    const struct bw_layout_info *li;const struct bw_partition *parts,*part=0;
    const struct bw_span *s;struct bw_span tgt;
    char before[4][65]={{0}},after[4][65]={{0}},actual[65];
    struct bw_hash hexpect,hflash;unsigned count,i,pb,done;uint32_t off,good_bytes=0,skipped=0;
    uint32_t oob=r->restore_oob,write_total,span_cap,limit,truncated=0,truncated_ff=0,img_bad_total=0;
    size_t k=0,hash_bytes=0,img_block=0;
    int absolute;
    if(!error)return -1;error[0]=0;
    if(!r||r->count!=1||r->kind!=BW_SYSTEM)return bw_fail(error,"invalid restore result");
    if(!p||!scratch||work_bytes<BW_ERASE_SIZE||!p->is_bad||!p->read||!p->erase||!p->write_page)
        return bw_fail(error,"incomplete verified NAND adapter/scratch");
    if((p->capabilities&BW_REQUIRED)!=BW_REQUIRED)return bw_fail(error,"RAM/network/ECC/backup evidence gates are locked");
    li=bw_layout_info(layout);
    parts=bw_partitions(layout,&count);
    if(!li||!parts)return bw_fail(error,"raw partition restore requires an SG350H layout");
    if(r->restore_mode!=BW_RESTORE_PADBAD&&r->restore_mode!=BW_RESTORE_SKIPBAD&&
       r->restore_mode!=BW_RESTORE_OOB)
        return bw_fail(error,"restore mode was not resolved by validation");
    s=&r->writes[0];
    /* A whole-flash range names no partition: the validated span IS the
     * absolute target. The named-partition path still cross-checks the name
     * and the full partition geometry before touching anything. */
    if(!r->restore_range) {
        for(i=0;i<count;i++)if(name_is(parts[i].name,s->name)) {part=&parts[i];break;}
        if(!part||s->offset!=part->offset||s->capacity!=part->size)
            return bw_fail(error,"restore target changed after validation");
    }
    if(n!=s->length||n<BW_ERASE_SIZE)
        return bw_fail(error,"restore image length does not match the validated plan");
    absolute=r->restore_mode==BW_RESTORE_PADBAD||r->restore_mode==BW_RESTORE_OOB;
    if(!r->restore_range&&(r->restore_offset%BW_ERASE_SIZE||r->restore_offset>=s->capacity))
        return bw_fail(error,"restore offset does not match the validated plan");
    if(oob) {
        /* One OOB slice: the image is a whole number of erase blocks of
         * (page+OOB) bytes, so the data span is derived, not assumed. The
         * spare size is the chip's own (64 B / 128 B, reported by the live
         * mtd_info and already matched by validation); this is only a
         * sanity bound, not a second table to keep in sync. */
        img_block=(size_t)(BW_ERASE_SIZE/BW_PAGE_SIZE)*(BW_PAGE_SIZE+oob);
        if(r->restore_mode!=BW_RESTORE_OOB||oob>BW_PAGE_SIZE||n%img_block)
            return bw_fail(error,"OOB image length/stride does not match the validated plan");
        span_cap=(uint32_t)(n/img_block*BW_ERASE_SIZE);
    } else {
        if(r->restore_mode==BW_RESTORE_OOB)return bw_fail(error,"OOB restore mode without a stride");
        if(r->restore_mode==BW_RESTORE_SKIPBAD&&r->restore_offset)
            return bw_fail(error,"a compacted restore cannot start at an offset");
        /* padbad may be a slice; skipbad always covers the whole partition.
         * An image accepted with pad_tail ends part-way into a block, so the
         * span is the padded size: the block is erased and the tail stays
         * erased (0xFF), which the readback hash expects. */
        span_cap=absolute?(uint32_t)(n+r->restore_pad):s->capacity;
        if(absolute&&(uint32_t)(n+r->restore_pad)%BW_ERASE_SIZE)
            return bw_fail(error,"restore image length does not match the validated plan");
        if(r->restore_range) {
            if((uint64_t)s->offset+span_cap>BW_FLASH_SIZE)
                return bw_fail(error,"restore range runs past the end of flash");
        } else if(span_cap>s->capacity-r->restore_offset)
            return bw_fail(error,"restore slice runs past the end of the partition");
    }
    /* The executor works on the SLICE, never on the whole partition: a
     * whole-flash dump restores one partition at a time and, above the upload
     * buffer, one block run at a time, so every block outside this span --
     * including a partition's protected hole -- stays untouched. A range
     * restore is already absolute; it must not add restore_offset again. */
    tgt=*s;
    if(!r->restore_range)tgt.offset=s->offset+r->restore_offset;
    tgt.capacity=span_cap;
    if(tgt.capacity%BW_ERASE_SIZE)return bw_fail(error,"restore slice is not erase-block sized");
    pb=tgt.capacity/BW_ERASE_SIZE;
    limit=(uint32_t)n;
    bw_zero(bad,sizeof(bad));bw_zero(hw,sizeof(hw));
    /* Count bad blocks the image still needs a slot for: padbad needs all pb
     * of them (the file covers the partition), skipbad stops consuming file
     * blocks once the image is placed, so bad blocks in the untouched tail are
     * not "skipped" -- nothing was meant to go there. */
    /* Absolute modes keep every block at its original offset, so a bad block
     * costs exactly its own 128 KiB and nothing after it moves. An erased
     * slice at that offset means the block was already bad when the backup was
     * taken: the hole predates the restore, so leaving the block alone
     * reproduces the backup faithfully (a factory bad block inside kernel1 must
     * not make the whole slot unrestorable). Real data there has nowhere to go:
     * fail before the first erase instead of dropping it or shifting anything
     * (宁可失败不可错位). An OOB dump can say "bad" itself, through the
     * factory marker in the spare's first byte: those blocks are simply not
     * written, and their (padded) data is irrelevant. */
    {uint32_t need=oob?pb:(uint32_t)((n+BW_ERASE_SIZE-1)/BW_ERASE_SIZE),placed=0;
     for(off=tgt.offset;off<tgt.offset+tgt.capacity;off+=BW_ERASE_SIZE) {
         size_t bi=(size_t)(off-tgt.offset)/BW_ERASE_SIZE;
         int b,img_bad=0;
         /* Fail before the first erase when this slice touches a protected
          * block: a whole-flash restore must never take the bootweb window or
          * the U-Boot code with it. */
         if(!allowed(&tgt,off,BW_ERASE_SIZE,li))
             return bw_fail(error,"protected/overflowing target rejected");
         kick(p);b=p->is_bad(p->context,off);
         if(b<0||b>1)return bw_fail(error,"bad-block query failed");
         /* The spare opens with the factory bad-block marker. Measured on this
          * board's TC58BVG1S3HTA00 (page 2048, spare 64, ECC step 512 /
          * strength 4 / 8 B): bytes 0..1 are the marker, 2..33 the 32 ECC
          * bytes, 34..63 free -- so a mark left in EITHER of the first two
          * bytes counts. A marker that is absent (nanddump --bb=padbad fills
          * bad blocks with 0xFF, spare included) leaves the device's own table
          * as the only witness, which is why the two are OR-ed below. */
         if(oob&&(d[bi*img_block+BW_PAGE_SIZE]!=0xff||
                  d[bi*img_block+BW_PAGE_SIZE+1]!=0xff))img_bad=1;
         if(img_bad)img_bad_total++;
         if(b&&!img_bad&&absolute&&
            !block_ff(oob?d+bi*img_block:d+bi*BW_ERASE_SIZE,
                      oob?(size_t)BW_PAGE_SIZE+oob:BW_ERASE_SIZE,(unsigned)oob))
             return bw_fail(error,"bad block holds image data; it cannot be written and the bytes have nowhere to go (backup from a different unit?)");
         hw[bi]=(uint8_t)b;
         bad[bi]=(uint8_t)(b||img_bad);
         if(bad[bi]) {if(placed<need)skipped++;}
         else {good_bytes+=BW_ERASE_SIZE;placed++;}
     }}
    if(!absolute&&n>good_bytes) {
        /* A compacted dump assumes the partition still has the good blocks it
         * had when it was written. New bad blocks leave the tail of the image
         * with nowhere to go: stop at the partition end instead of running
         * into the next partition (which would corrupt unrelated data). The
         * unwritten tail is reported; when it is all 0xFF it was padding, and
         * when it holds real data the caller must say the partition is short. */
        limit=good_bytes;
        truncated=(uint32_t)n-limit;
        {size_t z=truncated;const uint8_t *q=d+limit;truncated_ff=1;
         while(z--)if(*q++!=0xff) {truncated_ff=0;break;}}
    }
    /* Nothing writable means nothing was restored: the readback would compare
     * two empty hashes and report success. Never let that pass as a restore. */
    if(!good_bytes)
        return bw_fail(error,"no block in this slice is writable: every block is bad or carries a bad-block marker");
    /* Sanity bound on the OOB roster. A real part has a handful of factory bad
     * blocks; a roster read with the wrong stride or polarity marks almost
     * every block, and the restore would then quietly write (almost) nothing.
     * 1/8 of the slice is far above any healthy chip, so refuse instead. */
    if(oob&&pb>=16&&img_bad_total*8>pb)
        return bw_fail(error,"OOB bad-block roster is implausible for this chip: spare stride/layout mismatch (refusing to skip most blocks)");
    if(!absolute&&!limit)
        return bw_fail(error,"partition has no good NAND block left for a compacted restore");
    progress(p,"preflight",0,pb);
    if(protected_hash(p,layout,scratch,before))return bw_fail(error,"cannot snapshot protected regions with ECC");
    /* Erase every GOOD block of this slice: leftover nodes from the old
     * content (jffs2/UBI scan the whole partition) must not survive inside the
     * range being restored, while blocks outside it are left alone. */
    progress(p,"erase",0,tgt.capacity);
    for(off=tgt.offset;off<tgt.offset+tgt.capacity;off+=BW_ERASE_SIZE) {
        if(hw[(off-tgt.offset)/BW_ERASE_SIZE])continue;
        if(!allowed(&tgt,off,BW_ERASE_SIZE,li)||p->erase(p->context,off)) {
            bw_fail(error,"NAND erase failed; no automatic retry/success");goto audit;
        }
        progress(p,"erase",off-tgt.offset+BW_ERASE_SIZE,tgt.capacity);
    }
    /* Write. hexpect accumulates exactly the bytes the touched blocks must
     * return (file slice + 0xFF pad to the erase-block boundary); hflash
     * accumulates the readback of the same blocks in the same order. */
    write_total=oob?tgt.capacity:limit;
    progress(p,"write",0,write_total);
    bw_hash_init(&hexpect);bw_hash_init(&hflash);done=0;
    for(i=0;i<pb;i++) {
        const uint8_t *slice=0;uint32_t base;unsigned page;size_t z=0;
        if(bad[i])continue;
        if(oob) {
            /* OOB dump: the file interleaves page data with the spare area,
             * so rebuild the 128 KiB block page by page. */
            size_t bo=(size_t)i*img_block;
            for(page=0;page<BW_ERASE_SIZE;page+=BW_PAGE_SIZE)
                bw_copy(scratch+page,d+bo+(size_t)(page/BW_PAGE_SIZE)*(BW_PAGE_SIZE+oob),BW_PAGE_SIZE);
        } else {
            if(!absolute) {
                /* skipbad: the file is compacted, file block k goes into the
                 * k-th good block. limit < n only when new bad blocks ate the
                 * tail; the loop then ends exactly at the partition end. */
                if(k*BW_ERASE_SIZE>=limit)break;
                z=limit-k*BW_ERASE_SIZE;if(z>BW_ERASE_SIZE)z=BW_ERASE_SIZE;
                slice=d+k*BW_ERASE_SIZE;k++;
            } else {
                /* padbad: file block i belongs at absolute partition offset i. */
                z=n-(size_t)i*BW_ERASE_SIZE;if(z>BW_ERASE_SIZE)z=BW_ERASE_SIZE;
                slice=d+(size_t)i*BW_ERASE_SIZE;
            }
            bw_copy(scratch,slice,z);
            {unsigned j;for(j=z;j<BW_ERASE_SIZE;j++)scratch[j]=0xff;}
        }
        base=tgt.offset+(uint32_t)i*BW_ERASE_SIZE;
        bw_hash_add(&hexpect,scratch,BW_ERASE_SIZE);
        hash_bytes+=BW_ERASE_SIZE;
        /* An entirely erased source block only needs the erase: writing FF
         * pages back would be a no-op with extra wear. */
        if(!all_ff(scratch,BW_ERASE_SIZE)) {
            for(page=0;page<BW_ERASE_SIZE;page+=BW_PAGE_SIZE) {
                kick(p);
                if(!allowed(&tgt,base+page,BW_PAGE_SIZE,li)) {
                    bw_fail(error,"protected/overflowing target rejected");goto audit;
                }
                if(p->write_page(p->context,base+page,scratch+page)) {
                    bw_fail(error,"NAND page write failed; manual recovery required");goto audit;
                }
            }
        }
        done+=BW_ERASE_SIZE;
        progress(p,"write",done>write_total?write_total:done,write_total);
    }
    /* Readback: exactly the blocks the write loop touched must return the
     * expected bytes (skipbad leaves erased good blocks beyond the file
     * untouched, so they are neither expected nor verified). */
    done=0;
    {size_t remain=hash_bytes;
     for(i=0,off=tgt.offset;off<tgt.offset+tgt.capacity&&remain;off+=BW_ERASE_SIZE,i++) {
         if(bad[i])continue;
         kick(p);
         if(p->read(p->context,off,scratch,BW_ERASE_SIZE)) {bw_fail(error,"NAND readback/ECC failed");goto audit;}
         bw_hash_add(&hflash,scratch,BW_ERASE_SIZE);
         done+=BW_ERASE_SIZE;
         progress(p,"verify",done>hash_bytes?hash_bytes:(size_t)done,hash_bytes);
         remain-=BW_ERASE_SIZE;
     }
     if(remain)return bw_fail(error,"restore readback covered fewer blocks than written");}
    bw_hash_end(&hexpect,actual);
    {char expect[65];bw_hash_end(&hflash,expect);
     if(!bw_equal(actual,expect,65)) {bw_fail(error,"NAND restore readback SHA256 mismatch");goto audit;}}
audit:
    if(protected_hash(p,layout,scratch,after)||!bw_equal(before,after,sizeof(before)))
        return bw_fail(error,"protected region hash changed/read failed; NOT success");
    if(error[0])return -1;
    r->restore_skipped=skipped;
    r->restore_bad=skipped;
    r->restore_truncated=truncated;
    r->restore_truncated_ff=truncated?truncated_ff:0;
    progress(p,"complete",1,1);return 0;
}
/* Default entry point: every caller that predates the install options keeps
 * flags=0, i.e. exactly the behaviour it was tested with. */
int bw_execute(const void *v,size_t n,const char *base,uint32_t layout,
               const struct bw_port *p,void *work,size_t work_bytes,
               void *ubi_work,size_t ubi_work_bytes,char error[BW_ERROR_SIZE]) {
    return bw_execute_ex(v,n,base,layout,0,p,work,work_bytes,ubi_work,ubi_work_bytes,
                         error);
}
