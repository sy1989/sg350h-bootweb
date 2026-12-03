/* SPDX-License-Identifier: GPL-2.0-only */
/* -DBW_ALLOW_UBOOT_WRITE=1 lifts the default lock on the SG350H vendor
 * U-Boot code region (0x0..0x180000). Default is locked; only opt-in builds
 * may rewrite the boot loader itself. */
#ifndef BW_ALLOW_UBOOT_WRITE
#define BW_ALLOW_UBOOT_WRITE 0
#endif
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
/* Everything that must survive a flash operation. D840N V13 holds layer2+env
 * and the standalone bootweb below 0x300000; F7005 holds u-boot, the env erase
 * window, others (including bootweb) and the stock parameter tags below
 * 0x700000. Nothing in either range is writable through a package.
 * SG350H has no such contiguous boot range: kernel1 sits between the two UBI
 * concat halves, so the read-only partitions are listed one by one (boot with
 * BTL/U-Boot/env, others with the BootImageNum tag and the ZXICVID selector,
 * the jffs2 parameter tags and the GN25L95 calibration block). */
static unsigned protected_regions(uint32_t layout,struct region r[4]) {
    if(layout==BW_LAYOUT_F7005) {r[0].offset=0;r[0].size=0x700000;return 1;}
    if(layout==BW_LAYOUT_SG350H||layout==BW_LAYOUT_SG350H_STOCK) {
        /* SG350H write policy. Both layouts share the physical boot
         * partition: the vendor U-Boot code (BTL + u-boot.bin, 0x0..0x180000)
         * is LOCKED by default -- bricking it loses the only on-flash writer.
         * The 512 KiB env block (0x180000..0x200000) stays writable: changing
         * bootcmd to chain-load bootweb is the main reason to write the boot
         * partition at all. A build may lift the U-Boot lock deliberately
         * with -DBW_ALLOW_UBOOT_WRITE=1 (tools/build.py --allow-uboot-write).
         * The running recovery image window inside "others" (0x4300000..
         * 0x4700000) is protected in every configuration so bootweb cannot
         * erase itself; the vendor tag/VID blocks and all system partitions
         * stay writable. */
        unsigned n=0;
#if !BW_ALLOW_UBOOT_WRITE
        r[n].offset=0;r[n].size=BW_ENV_SG350H_OFFSET;n++;
#endif
        r[n].offset=BW_SG350H_BOOTWEB_OFFSET;r[n].size=BW_SG350H_BOOTWEB_SIZE;n++;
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
int bw_execute(const void *v,size_t n,const char *base,uint32_t layout,const struct bw_port *p,
               void *work,size_t work_bytes,void *ubi_work,size_t ubi_work_bytes,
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
    if(layout==BW_LAYOUT_SG350H)
        return bw_fail(error,"SG350H layout is validation-only; the concat UBI writer is not implemented");
    if(layout==BW_LAYOUT_SG350H_STOCK)
        return bw_fail(error,"SG350H vendor layout is validation-only; the 14-partition restore writer is not implemented");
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
