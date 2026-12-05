/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal libubigen port for the F7005/D840N recovery image.
 *
 * The input is the raw squashfs "root" member of a standard OpenWrt
 * sysupgrade.bin. The output is the exact PEB stream ubinize would produce for
 * a static "rootfs" volume plus an empty dynamic "rootfs_data" volume, except
 * that rootfs_data PEBs are left erased (Linux fstools formats the overlay on
 * first boot). Header layouts and CRC coverage mirror mtd-utils libubigen.
 */
#include "internal.h"
#include "bootweb.h"

#define UBI_PEB_SIZE      0x20000u
#define UBI_PAGE_SIZE     0x800u
#define UBI_VID_OFFSET    0x800u
#define UBI_DATA_OFFSET   0x1000u
#define UBI_LEB_SIZE      (UBI_PEB_SIZE - UBI_DATA_OFFSET)
#define UBI_LAYOUT_PEBS   2u
#define UBI_MAX_VOLUMES   128u
#define UBI_VTBL_RECORD   172u
#define UBI_VTBL_SIZE     BW_UBI_VTBL_SIZE
#define UBI_LAYOUT_ID     0x7fffefffu
#define UBI_STATIC        2u
#define UBI_DYNAMIC       1u
#define UBI_COMPAT_REJECT 5u
/* Keep the same bad-block reserve the released F7005 image used:
 * 1856 PEBs - 2 layout - 198 rootfs - 1614 rootfs_data = 42. */
#define UBI_RESERVE_PEBS  42u
/* CONFIG_MTD_UBI_BEB_LIMIT defaults to 20 per 1024 PEBs. During attach the
 * kernel subtracts those from avail_pebs (vtbl.c: init_volumes fails with
 * -ENOSPC when the volume table reserves more), and wl.c warns when none are
 * left for bad-block replacement. Never give rootfs_data the whole device. */
#define UBI_BEB_LIMIT_PER_1024 20u
static uint32_t ubi_beb_reserve(uint32_t good) {
    return (uint32_t)(((uint64_t)good*UBI_BEB_LIMIT_PER_1024)/1024u)+8u;
}

static void be16(uint8_t *p, uint16_t v) {p[0]=(uint8_t)(v>>8);p[1]=(uint8_t)v;}
static void be32(uint8_t *p, uint32_t v) {
    p[0]=(uint8_t)(v>>24);p[1]=(uint8_t)(v>>16);p[2]=(uint8_t)(v>>8);p[3]=(uint8_t)v;
}
static void be64(uint8_t *p, uint64_t v) {
    be32(p,(uint32_t)(v>>32));be32(p+4,(uint32_t)v);
}
static void ec_header(uint8_t *p, uint32_t image_seq) {
    bw_zero(p,64);
    be32(p+0,0x55424923u);          /* UBI# */
    p[4]=1;                          /* UBI_VERSION */
    be64(p+8,1);                     /* erase counter */
    be32(p+16,UBI_VID_OFFSET);
    be32(p+20,UBI_DATA_OFFSET);
    be32(p+24,image_seq);
    be32(p+60,bw_crc32_ubi(p,60));
}
static void vid_header(uint8_t *p, uint32_t image_seq, uint32_t vol_id,
                       uint32_t lnum, uint8_t vol_type, uint32_t data_size,
                       uint32_t used_ebs, uint32_t data_crc, uint8_t compat) {
    (void)image_seq;
    bw_zero(p,64);
    be32(p+0,0x55424921u);          /* UBI! */
    p[4]=1;
    p[5]=vol_type;
    p[6]=0;                          /* copy_flag */
    p[7]=compat;
    be32(p+8,vol_id);
    be32(p+12,lnum);
    be32(p+16,0);                    /* leb_ver (legacy field) */
    be32(p+20,data_size);
    be32(p+24,used_ebs);
    be32(p+28,0);                    /* data_pad */
    be32(p+32,data_crc);
    be64(p+40,0);                    /* sqnum */
    be32(p+60,bw_crc32_ubi(p,60));
}
static void vtbl_record(uint8_t *r, uint32_t reserved_pebs, uint8_t type,
                        const char *name, uint8_t flags) {
    size_t i,n=0;
    bw_zero(r,UBI_VTBL_RECORD);
    be32(r+0,reserved_pebs);
    be32(r+4,1);                     /* alignment */
    be32(r+8,0);                     /* data_pad */
    r[12]=type;
    r[13]=0;                         /* upd_marker */
    while(name[n]&&n<127)n++;
    be16(r+14,(uint16_t)n);
    for(i=0;i<n;i++)r[16+i]=(uint8_t)name[i];
    r[144]=flags;
    be32(r+168,bw_crc32_ubi(r,168));
}
static void peb(uint8_t *p, uint32_t image_seq, uint8_t vol_type,
                uint32_t vol_id, uint32_t lnum, uint32_t data_size,
                uint32_t used_ebs, uint32_t data_crc, uint8_t compat,
                const uint8_t *data, size_t length) {
    size_t i;
    for(i=0;i<UBI_PEB_SIZE;i++)p[i]=0xff;
    ec_header(p,image_seq);
    vid_header(p+UBI_VID_OFFSET,image_seq,vol_id,lnum,vol_type,data_size,
               used_ebs,data_crc,compat);
    if(data&&length) {
        if(length>UBI_LEB_SIZE)length=UBI_LEB_SIZE;
        bw_copy(p+UBI_DATA_OFFSET,data,length);
    }
}
size_t bw_ubi_length(size_t root_len,uint32_t peb_count) {
    size_t pebs=(root_len+UBI_LEB_SIZE-1)/UBI_LEB_SIZE;
    if(pebs+UBI_LAYOUT_PEBS>peb_count)return 0;
    return (UBI_LAYOUT_PEBS+pebs)*UBI_PEB_SIZE;
}
int bw_ubi_plan_init_ex(struct bw_ubi_plan *pl,const void *root,size_t root_len,
                        uint32_t peb_count,uint32_t reserve,size_t *stream_len,
                        char error[BW_ERROR_SIZE]) {
    uint32_t i;
    if(error)error[0]=0;
    if(stream_len)*stream_len=0;
    if(!pl||!root||!stream_len||root_len<4)return bw_fail(error,"empty squashfs root");
    if(!bw_equal(root,"hsqs",4))return bw_fail(error,"root is not a squashfs image");
    /* Even when the caller asks for 0, keep the kernel's bad-PEB reserve free.
     * A table that claims every good PEB cannot be attached (init_volumes
     * compares the sum of reserved_pebs against avail_pebs). */
    {
        uint32_t minimum=ubi_beb_reserve(peb_count);
        if(reserve<minimum)reserve=minimum;
    }
    if(!peb_count||peb_count<=UBI_LAYOUT_PEBS+reserve+1)
        return bw_fail(error,"UBI partition is too small");
    pl->root=root;pl->root_len=root_len;
    pl->rootfs_pebs=(uint32_t)((root_len+UBI_LEB_SIZE-1)/UBI_LEB_SIZE);
    if(pl->rootfs_pebs>peb_count-UBI_LAYOUT_PEBS-reserve-1)
        return bw_fail(error,"rootfs does not fit the UBI partition");
    /* SG350H passes its measured bad-block count as `reserve`, so
     * rootfs_data takes every remaining good PEB. That keeps
     * avail_eraseblocks at 0 and stops 05_zte_ubi_overlay_prepare from
     * deleting and recreating the volume on first boot. */
    pl->data_pebs=peb_count-UBI_LAYOUT_PEBS-pl->rootfs_pebs-reserve;
    if(!pl->data_pebs)return bw_fail(error,"no space left for rootfs_data");
    /*
     * Derive the image sequence from the payload: a reflash of a different
     * rootfs gets a different sequence, so UBI detects a half-written image
     * instead of mixing headers from two builds.
     */
    pl->image_seq=bw_crc32_ubi(root,root_len);
    if(!pl->image_seq)pl->image_seq=1;
    bw_zero(pl->vtbl,sizeof(pl->vtbl));
    for(i=0;i<UBI_MAX_VOLUMES;i++)
        be32(pl->vtbl+(size_t)i*UBI_VTBL_RECORD+168,
             bw_crc32_ubi(pl->vtbl+(size_t)i*UBI_VTBL_RECORD,168));
    vtbl_record(pl->vtbl+0*UBI_VTBL_RECORD,pl->rootfs_pebs,UBI_STATIC,"rootfs",0);
    vtbl_record(pl->vtbl+1*UBI_VTBL_RECORD,pl->data_pebs,UBI_DYNAMIC,"rootfs_data",0);
    *stream_len=((size_t)UBI_LAYOUT_PEBS+pl->rootfs_pebs)*UBI_PEB_SIZE;
    return 0;
}
int bw_ubi_plan_init(struct bw_ubi_plan *pl,const void *root,size_t root_len,
                     uint32_t peb_count,size_t *stream_len,char error[BW_ERROR_SIZE]) {
    return bw_ubi_plan_init_ex(pl,root,root_len,peb_count,UBI_RESERVE_PEBS,
                               stream_len,error);
}
void bw_ubi_plan_peb(const struct bw_ubi_plan *pl,uint32_t index,void *out) {
    uint8_t *dst=out;
    if(index<UBI_LAYOUT_PEBS) {
        peb(dst,pl->image_seq,UBI_DYNAMIC,UBI_LAYOUT_ID,index,0,0,0,
            UBI_COMPAT_REJECT,pl->vtbl,UBI_VTBL_SIZE);
    } else {
        uint32_t lnum=index-UBI_LAYOUT_PEBS;
        size_t done=(size_t)lnum*UBI_LEB_SIZE,chunk=pl->root_len-done;
        if(chunk>UBI_LEB_SIZE)chunk=UBI_LEB_SIZE;
        peb(dst,pl->image_seq,UBI_STATIC,0,lnum,(uint32_t)chunk,pl->rootfs_pebs,
            bw_crc32_ubi(pl->root+done,chunk),0,pl->root+done,chunk);
    }
}
int bw_ubi_build(const void *root,size_t root_len,uint32_t peb_count,
                 void *out,size_t out_capacity,size_t *out_len,
                 char error[BW_ERROR_SIZE]) {
    struct bw_ubi_plan pl;
    size_t need=0,i;
    if(error)error[0]=0;
    if(!root||!out||!out_len)return bw_fail(error,"empty squashfs root");
    if(bw_ubi_plan_init(&pl,root,root_len,peb_count,&need,error))return -1;
    if(need>out_capacity)return bw_fail(error,"UBI work buffer is too small");
    for(i=0;i<need;i+=UBI_PEB_SIZE)
        bw_ubi_plan_peb(&pl,(uint32_t)(i/UBI_PEB_SIZE),(uint8_t *)out+i);
    *out_len=need;
    return 0;
}

/* ---- rebuild an empty UBI device (ZWRT reset) ----------------------------
 * The ZWRT rootfs is inside kernel1; ubi0 is concat(ubiconcat0,ubiconcat1)
 * and holds only the overlay / volume state. Erasing both halves and writing
 * a fresh layout volume is exactly `ubiformat` + first-boot `ubimkvol
 * rootfs_data`, i.e. the vendor's reset -- without touching the bootable
 * kernel1. Every PEB gets an EC header so the kernel attaches immediately;
 * bad PEBs are left alone and simply skipped, as UBI expects. */
static void empty_vtbl(uint8_t *v) {
    unsigned i;
    bw_zero(v,UBI_VTBL_SIZE);
    for(i=0;i<UBI_MAX_VOLUMES;i++)
        be32(v+(size_t)i*UBI_VTBL_RECORD+168,
             bw_crc32_ubi(v+(size_t)i*UBI_VTBL_RECORD,168));
}
static int write_pages(const struct bw_port *p,uint32_t at,const uint8_t *buf,
                       uint32_t pages,char error[BW_ERROR_SIZE]) {
    uint32_t i;
    for(i=0;i<pages;i++)
        if(p->write_page(p->context,at+i*UBI_PAGE_SIZE,buf+i*UBI_PAGE_SIZE))
            return bw_fail(error,"UBI page write failed");
    return 0;
}
int bw_ubi_format_range(const struct bw_port *p,uint32_t offset,uint32_t size,
                        uint32_t seq,int with_layout,void *work,size_t work_bytes,
                        uint32_t *done,uint32_t total,uint32_t *skipped,
                        char error[BW_ERROR_SIZE]) {
    uint8_t *peb=work;
    uint32_t n=size/UBI_PEB_SIZE,i,layout=0;
    if(!p||!peb||work_bytes<UBI_PEB_SIZE||!done||!skipped||!n||size%UBI_PEB_SIZE)
        return bw_fail(error,"UBI format needs a block-aligned range and a 128 KiB buffer");
    for(i=0;i<n;i++) {
        uint32_t at=offset+i*UBI_PEB_SIZE,j;
        int b=p->is_bad?p->is_bad(p->context,at):0;
        if(b<0)return bw_fail(error,"UBI bad-block query failed");
        if(b) {(*skipped)++;goto next;}
        if(p->erase(p->context,at))return bw_fail(error,"UBI erase failed");
        if(with_layout&&layout<UBI_LAYOUT_PEBS) {
            for(j=0;j<UBI_PEB_SIZE;j++)peb[j]=0xff;
            empty_vtbl(peb+UBI_DATA_OFFSET);
            ec_header(peb,seq);
            /* Same VID fields the working D840N/F7005 generator writes: the
             * layout volume is read by LEB number, its data_size is unused. */
            vid_header(peb+UBI_VID_OFFSET,seq,UBI_LAYOUT_ID,layout,UBI_DYNAMIC,
                       0,0,0,UBI_COMPAT_REJECT);
            if(write_pages(p,at,peb,UBI_PEB_SIZE/UBI_PAGE_SIZE,error))return -1;
            layout++;
        } else {
            for(j=0;j<UBI_PAGE_SIZE;j++)peb[j]=0xff;
            ec_header(peb,seq);
            if(write_pages(p,at,peb,1,error))return -1;
        }
next:
        (*done)++;
        if((*done&15u)==0) {
            if(p->watchdog)p->watchdog(p->context);
            if(p->progress)p->progress(p->context,"ubi",*done,total);
        }
    }
    return 0;
}
int bw_ubi_reset(const struct bw_port *p,uint32_t *skipped,void *work,
                 size_t work_bytes,char error[BW_ERROR_SIZE]) {
    static const char salt[]="zwrt-ubi-reset-v1";
    uint8_t hdr[64];
    uint32_t seq,done=0,bad=0,total;
    if(error)error[0]=0;
    if(skipped)*skipped=0;
    if(!p||!p->read||!p->erase||!p->write_page||!work||work_bytes<UBI_PEB_SIZE)
        return bw_fail(error,"UBI reset needs read/erase/write and a 128 KiB buffer");
    if(BW_PAGE_SIZE!=UBI_PAGE_SIZE||BW_ERASE_SIZE!=UBI_PEB_SIZE)
        return bw_fail(error,"UBI layout assumes 2 KiB pages and 128 KiB blocks");
    seq=bw_crc32_ubi(salt,sizeof(salt)-1);
    if(!seq)seq=1;
    total=(BW_SG350H_UBICONCAT0_SIZE+BW_SG350H_UBICONCAT1_SIZE)/UBI_PEB_SIZE;
    if(p->progress)p->progress(p->context,"ubi",0,total);
    if(bw_ubi_format_range(p,BW_SG350H_UBICONCAT0_OFFSET,BW_SG350H_UBICONCAT0_SIZE,
                           seq,1,work,work_bytes,&done,total,&bad,error))return -1;
    if(bw_ubi_format_range(p,BW_SG350H_UBICONCAT1_OFFSET,BW_SG350H_UBICONCAT1_SIZE,
                           seq,0,work,work_bytes,&done,total,&bad,error))return -1;
    /* Prove the head of each half really carries a UBI header now. */
    if(p->read(p->context,BW_SG350H_UBICONCAT0_OFFSET,hdr,4)||
       bw_be32(hdr)!=0x55424923u)
        return bw_fail(error,"UBI readback at ubiconcat0 failed");
    if(p->read(p->context,BW_SG350H_UBICONCAT1_OFFSET,hdr,4)||
       bw_be32(hdr)!=0x55424923u)
        return bw_fail(error,"UBI readback at ubiconcat1 failed");
    /* No final progress here: the service sets "ubi-done" first, then wakes
     * the server, so a poll served by that callback sees the finished phase. */
    if(skipped)*skipped=bad;
    return 0;
}


/* ---- SG350H: kernel1 + ubi0 over the two concat halves -------------------
 * ubi0 is concat(ubiconcat0 32M @0x200000, ubiconcat1 179M @0x4c00000) with
 * kernel1 sitting in the hole between them, so every erase/write/read has to
 * translate a logical PEB number first. Two shapes, decided from the table:
 *   - no usable table: build layout + rootfs + rootfs_data over every good
 *     PEB, rootfs_data taking all the rest so 05_zte_ubi_overlay_prepare does
 *     not recreate it on first boot (phase "ubi-rebuild");
 *   - healthy table and a squashfs that still fits the rootfs volume: keep the
 *     table and the image_seq, rewrite rootfs in place, free the mapped overlay
 *     LEBs (phase "ubi-wipe");
 *   - BW_INSTALL_FORCE_REBUILD: skip that judgement and always do the first
 *     shape, for a table the operator does not trust.
 *
 * A previous UBI is never *kept*: the old rootfs_data always goes away, since
 * its upper layer shadows new files of the same path, its stale libraries from
 * installed packages sit on top of the new /usr/lib, and /etc/config can hold
 * options the new build rejects. Preserving settings is sysupgrade's job -- it
 * copies a whitelist (/etc/sysupgrade.conf, /lib/upgrade/keep.d) onto a fresh
 * volume instead of replaying the whole overlay.
 *
 * What is reused is the *layout*: with a healthy table the install rewrites the
 * rootfs LEBs in place and frees the mapped overlay LEBs, so only those PEBs
 * are erased instead of all 1688. Free PEBs keep their headers and the
 * image_seq is reused, which is what lets attach come up without scrubbing the
 * rest of the device.
 *
 * kernel1 is written LAST: if the UBI phase fails, the old slot still boots
 * something. Nothing here touches the U-Boot region. */
#define SG_UBI_PEBS      (BW_SG350H_UBI_SIZE / UBI_PEB_SIZE)
#define SG_CONCAT0_PEBS  (BW_SG350H_UBICONCAT0_SIZE / UBI_PEB_SIZE)
#define SG_BAD_BYTES     ((SG_UBI_PEBS + 7u) / 8u)

static uint32_t sg_peb_at(uint32_t k) {
    if(k<SG_CONCAT0_PEBS)return BW_SG350H_UBICONCAT0_OFFSET+k*UBI_PEB_SIZE;
    return BW_SG350H_UBICONCAT1_OFFSET+(k-SG_CONCAT0_PEBS)*UBI_PEB_SIZE;
}
static int sg_is_bad(const uint8_t *map,uint32_t k) {
    return (map[k>>3]&(uint8_t)(1u<<(k&7u)))!=0;
}
static void sg_step(const struct bw_port *p,uint32_t done,const char *phase) {
    if(p->watchdog)p->watchdog(p->context);
    if(p->progress)p->progress(p->context,phase,done,SG_UBI_PEBS);
}
static int sg_read_peb(const struct bw_port *p,uint32_t at,uint8_t *buf,
                       char error[BW_ERROR_SIZE]) {
    if(p->read(p->context,at,buf,UBI_PEB_SIZE))
        return bw_fail(error,"UBI PEB read/ECC failed");
    return 0;
}
static int sg_erase(const struct bw_port *p,uint32_t at,char error[BW_ERROR_SIZE]) {
    if(p->erase(p->context,at))return bw_fail(error,"UBI PEB erase failed");
    return 0;
}
static int sg_vid_ok(const uint8_t *vid) {
    return bw_be32(vid)==0x55424921u&&bw_crc32_ubi(vid,60)==bw_be32(vid+60);
}
/* Classify one PEB from its EC + VID headers (a 4 KiB read, cheap enough to run
 * over all 1688). A LEB number outside the volume's reserved range is reported
 * as free: it cannot belong to a volume that never grew that far. */
#define SG_FREE     0
#define SG_LAYOUT   1
#define SG_ROOTFS   2
#define SG_OVERLAY  3
#define SG_FASTMAP  4
static int sg_kind(const struct bw_port *p,uint32_t phys,uint8_t *buf,
                   int rec0,int rec1,uint32_t rootfs_pebs,uint32_t data_pebs,
                   uint32_t *lnum,char error[BW_ERROR_SIZE]) {
    uint32_t vol;
    if(p->read(p->context,phys,buf,2*UBI_PAGE_SIZE))
        return bw_fail(error,"UBI header read failed");
    *lnum=0;
    if(bw_be32(buf)!=0x55424923u)return SG_FREE;
    /* UBI_FM_SB bit: a fastmap block holds a superblock, not volume data. Its
     * map describes LEBs this pass is about to unmap, so it has to go too. */
    if(buf[4]&0x80u)return SG_FASTMAP;
    if(!sg_vid_ok(buf+UBI_VID_OFFSET))return SG_FREE;
    vol=bw_be32(buf+UBI_VID_OFFSET+8);
    *lnum=bw_be32(buf+UBI_VID_OFFSET+12);
    if(vol==UBI_LAYOUT_ID)return SG_LAYOUT;
    if((int)vol==rec0&&*lnum<rootfs_pebs)return SG_ROOTFS;
    if((int)vol==rec1&&*lnum<data_pebs)return SG_OVERLAY;
    return SG_FREE;
}
/* Hand one PEB back to the free pool: erase it and leave only an EC header.
 * The image_seq is kept, so attach still sees a single consistent image. */
static int sg_free_peb(const struct bw_port *p,uint32_t phys,uint8_t *buf,
                       uint32_t lseq,char error[BW_ERROR_SIZE]) {
    unsigned j;
    if(sg_erase(p,phys,error))return -1;
    for(j=0;j<UBI_PEB_SIZE;j++)buf[j]=0xff;
    ec_header(buf,lseq);
    return write_pages(p,phys,buf,1,error);
}
/* Read the first page of every OOB-clean block and retire the ones the mark
 * does not cover: a PEB lost to erase/program failure reads back all-zero
 * (the kernel's ubi_io_read reports it as a bad header, scan moves it to
 * bad_peb_list and writes the OOB mark only once it runs). The OOB factory
 * mark alone therefore trails the kernel's view, and a volume table built on
 * that stale count claims PEBs the attach cannot provide -- init_volumes
 * answers -ENOSPC and the box bootloops even though kernel1 is bit-perfect.
 * Reading at most one page per block costs a few seconds over 1688 blocks.
 * Retiring an alien-data block here is harmless: the kernel would not count
 * it either, and erring on the low side keeps reserved_pebs <= avail_pebs. */
static int sg_scan(const struct bw_port *p,uint8_t *map,uint32_t *good,
                   uint8_t *buf,char error[BW_ERROR_SIZE]) {
    uint32_t k;*good=0;bw_zero(map,SG_BAD_BYTES);
    for(k=0;k<SG_UBI_PEBS;k++) {
        int b=p->is_bad(p->context,sg_peb_at(k));
        if(b<0)return bw_fail(error,"UBI bad-block query failed");
        if(!b) {
            unsigned j;int all_zero=1;
            if(p->read(p->context,sg_peb_at(k),buf,BW_PAGE_SIZE))all_zero=1;
            else for(j=0;j<BW_PAGE_SIZE;j++)if(buf[j]){all_zero=0;break;}
            if(all_zero)b=1;
        }
        if(b)map[k>>3]|=(uint8_t)(1u<<(k&7u));else (*good)++;
        if((k&255u)==0)sg_step(p,k,"ubi-scan");
    }
    return 0;
}
/* Build the whole device: layout (2 PEBs) + rootfs, then one EC header for
 * every remaining good PEB. A single image_seq covers all of them, so attach
 * never mixes a previous image in. */
static int sg_build(const uint8_t *root,size_t root_len,const struct bw_port *p,
                    uint8_t *buf,const uint8_t *map,uint32_t good,
                    char error[BW_ERROR_SIZE]) {
    struct bw_ubi_plan pl;size_t need=0;uint32_t i,k=0,wrote=0;
    if(bw_ubi_plan_init_ex(&pl,root,root_len,good,0,&need,error))return -1;
    for(i=0;i<(uint32_t)(need/UBI_PEB_SIZE);i++) {
        uint32_t phys;
        while(k<SG_UBI_PEBS&&sg_is_bad(map,k))k++;
        if(k>=SG_UBI_PEBS)return bw_fail(error,"not enough good PEBs for the UBI image");
        phys=sg_peb_at(k++);
        bw_ubi_plan_peb(&pl,i,buf);
        if(sg_erase(p,phys,error))return -1;
        if(write_pages(p,phys,buf,UBI_PEB_SIZE/UBI_PAGE_SIZE,error))return -1;
        wrote++;
        if((wrote&7u)==0)sg_step(p,wrote,"ubi-rebuild");
    }
    for(;k<SG_UBI_PEBS;k++) {
        uint32_t phys;unsigned j;
        if(sg_is_bad(map,k))continue;
        phys=sg_peb_at(k);
        if(sg_erase(p,phys,error))return -1;
        for(j=0;j<UBI_PAGE_SIZE;j++)buf[j]=0xff;
        ec_header(buf,pl.image_seq);
        if(write_pages(p,phys,buf,1,error))return -1;
        wrote++;
        if((wrote&31u)==0)sg_step(p,wrote,"ubi-rebuild");
    }
    sg_step(p,SG_UBI_PEBS,"ubi-rebuild");
    return 0;
}
/* Layout volume lookup: VID names 0x7fffefff; ubiformat writes the two copies
 * into the first good blocks. 0 = found, 1 = not found, -1 = read error. */
static int sg_find_layout(const struct bw_port *p,const uint8_t *map,uint8_t *buf,
                          uint32_t *phys_out,uint32_t *seq_out,int which,
                          char error[BW_ERROR_SIZE]) {
    uint32_t k;
    for(k=0;k<SG_UBI_PEBS&&k<8;k++) {
        uint32_t phys=sg_peb_at(k);
        if(sg_is_bad(map,k))continue;
        if(sg_read_peb(p,phys,buf,error))return -1;
        if(bw_be32(buf)!=0x55424923u)continue;
        if(!sg_vid_ok(buf+UBI_VID_OFFSET))continue;
        if(bw_be32(buf+UBI_VID_OFFSET+8)!=UBI_LAYOUT_ID)continue;
        if(bw_be32(buf+UBI_VID_OFFSET+12)!=(uint32_t)which)continue;
        *phys_out=phys;*seq_out=bw_be32(buf+24);
        return 0;
    }
    return 1;
}
static int sg_vtbl_find(const uint8_t *vtbl,const char *name) {
    uint32_t i;size_t n=0;
    while(name[n])n++;
    for(i=0;i<UBI_MAX_VOLUMES;i++) {
        const uint8_t *rec=vtbl+(size_t)i*UBI_VTBL_RECORD;
        if(!bw_be32(rec))continue;
        if(((uint32_t)rec[14]<<8|rec[15])!=n)continue;
        if(!bw_equal(rec+16,name,n))continue;
        if(bw_crc32_ubi(rec,168)!=bw_be32(rec+168))continue;
        return (int)i;
    }
    return -1;
}
/* An attach is rejected by the kernel when the volume table and the VID
 * headers disagree (drivers/mtd/ubi/vtbl.c check_av: "bad attaching
 * information, error 3"). ZWRT creates rootfs with `ubimkvol` (a DYNAMIC
 * volume), while this writer emits STATIC VID headers. Reusing a table built
 * by the running system therefore produces a mixed UBI image that never
 * mounts -- the classic symptom "kernel1 is bit-perfect, UBI has all its
 * data, yet the box reboots into the recovery window". Only a table that
 * describes exactly the layout written below may be reused; anything else
 * has to fall back to sg_build(), where the table and every LEB come from
 * the same generator. This is independent of old/new partition layouts. */
static int sg_table_compatible(const struct bw_port *p,const uint8_t *vtbl,
                               int rec0,int rec1,uint32_t good,
                               const uint8_t *map,uint8_t *buf,
                               uint32_t lseq,char error[BW_ERROR_SIZE]) {
    const uint8_t *r0=vtbl+(size_t)rec0*UBI_VTBL_RECORD;
    const uint8_t *r1=vtbl+(size_t)rec1*UBI_VTBL_RECORD;
    uint32_t p0=bw_be32(r0),p1=bw_be32(r1),phys2=0,seq2=0;
    int r;
    if(r0[12]!=UBI_STATIC||r1[12]!=UBI_DYNAMIC)return 0;
    if(bw_be32(r0+4)!=1u||bw_be32(r1+4)!=1u)return 0;   /* alignment */
    if(bw_be32(r0+8)||bw_be32(r1+8))return 0;            /* data_pad */
    if(r0[13]||r1[13]||r0[144]||r1[144])return 0;        /* upd_marker/flags */
    if(!p0||!p1||p0+p1+UBI_LAYOUT_PEBS+ubi_beb_reserve(good)>good)return 0;
    r=sg_find_layout(p,map,buf,&phys2,&seq2,1,error);
    if(r<0)return -1;
    if(r>0||seq2!=lseq)return 0;   /* one copy or mixed image_seq: rebuild */
    return 1;
}
/* Readback from the kernel's point of view, over every byte that was written:
 * both layout copies must parse and agree on image_seq, the volume table must
 * name both volumes with the right types, and EVERY rootfs LEB must exist
 * exactly once with a consistent EC + VID header (foreign image_seq, wrong
 * used_ebs, stale lnum, duplicate) and a data area byte-identical to the
 * package (all-0xFF for the pad tail of a shrunk rootfs). A failure here
 * means the flashed UBI cannot attach or mount, so the install must not
 * claim success and must name the problem instead. */
static int sg_verify(const struct bw_port *p,const uint8_t *map,
                     const uint8_t *root,size_t root_len,uint8_t *buf,
                     char error[BW_ERROR_SIZE]) {
    uint8_t vtbl[UBI_VTBL_SIZE],seen[SG_BAD_BYTES];
    uint32_t phys0=0,seq0=0,phys1=0,seq1=0,k,rec0,rec1,p0,expected;
    int r;
    r=sg_find_layout(p,map,buf,&phys0,&seq0,0,error);
    if(r<0)return -1;
    if(r>0)return bw_fail(error,"ubi0 readback failed: layout volume copy 0 missing");
    r=sg_find_layout(p,map,buf,&phys1,&seq1,1,error);
    if(r<0)return -1;
    if(r>0)return bw_fail(error,"ubi0 readback failed: layout volume copy 1 missing");
    if(seq0!=seq1)return bw_fail(error,"ubi0 readback failed: layout copies disagree on image_seq");
    if(sg_read_peb(p,phys0,buf,error))return -1;
    bw_copy(vtbl,buf+UBI_DATA_OFFSET,UBI_VTBL_SIZE);
    rec0=(uint32_t)sg_vtbl_find(buf+UBI_DATA_OFFSET,"rootfs");
    rec1=(uint32_t)sg_vtbl_find(buf+UBI_DATA_OFFSET,"rootfs_data");
    if((int)rec0<0||(int)rec1<0)
        return bw_fail(error,"ubi0 readback failed: volume table mismatch");
    if(buf[UBI_DATA_OFFSET+(size_t)rec0*UBI_VTBL_RECORD+12]!=UBI_STATIC)
        return bw_fail(error,"ubi0 readback failed: rootfs volume type mismatch");
    if(buf[UBI_DATA_OFFSET+(size_t)rec1*UBI_VTBL_RECORD+12]!=UBI_DYNAMIC)
        return bw_fail(error,"ubi0 readback failed: rootfs_data volume type mismatch");
    p0=bw_be32(vtbl+(size_t)rec0*UBI_VTBL_RECORD);
    expected=(uint32_t)((root_len+UBI_LEB_SIZE-1)/UBI_LEB_SIZE);
    if(!p0||p0<expected||p0>SG_UBI_PEBS)
        return bw_fail(error,"ubi0 readback failed: rootfs reserved_pebs wrong for the package");
    bw_zero(seen,sizeof(seen));
    for(k=0;k<SG_UBI_PEBS;k++) {
        uint32_t phys,lnum,vol,want,chunk;unsigned j;
        if(sg_is_bad(map,k))continue;
        phys=sg_peb_at(k);
        if(p->read(p->context,phys,buf,UBI_DATA_OFFSET))
            return bw_fail(error,"ubi0 verify failed: PEB read error");
        /* No valid EC header is what an erased or power-cut PEB looks like:
         * attach does not reject it (scan_peb schedules the erase), so neither
         * does the verify. Only a GOOD EC header with a foreign image_seq is
         * fatal (attach answers -EINVAL "bad image sequence number"). */
        if(bw_be32(buf)!=0x55424923u||
           buf[4]!=1u||bw_be32(buf+16)!=UBI_VID_OFFSET||
           bw_be32(buf+20)!=UBI_DATA_OFFSET||bw_crc32_ubi(buf,60)!=bw_be32(buf+60))
            continue;
        if(bw_be32(buf+24)!=seq0)
            return bw_fail(error,"ubi0 verify failed: PEB carries a foreign image_seq");
        if(!sg_vid_ok(buf+UBI_VID_OFFSET))continue;    /* free PEB */
        vol=bw_be32(buf+UBI_VID_OFFSET+8);
        lnum=bw_be32(buf+UBI_VID_OFFSET+12);
        if(vol==UBI_LAYOUT_ID)continue;
        if(vol!=rec0)
            return bw_fail(error,"ubi0 verify failed: non-rootfs volume data still mapped");
        if(lnum>=p0)
            return bw_fail(error,"ubi0 verify failed: rootfs LEB beyond the reserved range");
        if(seen[lnum>>3]&(uint8_t)(1u<<(lnum&7u)))
            return bw_fail(error,"ubi0 verify failed: duplicate rootfs LEB");
        seen[lnum>>3]|=(uint8_t)(1u<<(lnum&7u));
        if(buf[UBI_VID_OFFSET+5]!=UBI_STATIC)
            return bw_fail(error,"ubi0 verify failed: rootfs LEB VID type disagrees with the volume table");
        if(bw_be32(buf+UBI_VID_OFFSET+24)!=p0)
            return bw_fail(error,"ubi0 verify failed: rootfs LEB used_ebs mismatch");
        want=lnum>=expected?UBI_LEB_SIZE:
             (uint32_t)(root_len-(size_t)lnum*UBI_LEB_SIZE);
        if(want>UBI_LEB_SIZE)want=UBI_LEB_SIZE;
        /* A shrunk rootfs pads its real last LEB to a full LEB: a static LEB
         * sitting before used_ebs-1 must carry a full LEB of data (kernel
         * validate_vid_hdr). */
        if(p0>expected&&lnum==expected-1&&want<UBI_LEB_SIZE)
            want=UBI_LEB_SIZE;
        if(bw_be32(buf+UBI_VID_OFFSET+20)!=want)
            return bw_fail(error,"ubi0 verify failed: rootfs LEB data_size mismatch");
        if(sg_read_peb(p,phys,buf,error))return -1;
        /* chunk bytes must match the package, everything behind them (the
         * pad tail of a padded last LEB, or a whole pad LEB) must be erased
         * 0xFF. */
        chunk=lnum>=expected?0:(uint32_t)(root_len-(size_t)lnum*UBI_LEB_SIZE);
        if(chunk>UBI_LEB_SIZE)chunk=UBI_LEB_SIZE;
        if(lnum<expected&&!bw_equal(buf+UBI_DATA_OFFSET,
                                    root+(size_t)lnum*UBI_LEB_SIZE,chunk))
            return bw_fail(error,"ubi0 verify failed: rootfs LEB data mismatch");
        for(j=chunk;j<UBI_LEB_SIZE;j++)if(buf[UBI_DATA_OFFSET+j]!=0xffu)
            return bw_fail(error,"ubi0 verify failed: pad LEB is not empty");
    }
    for(k=0;k<p0;k++)if(!(seen[k>>3]&(uint8_t)(1u<<(k&7u))))
        return bw_fail(error,"ubi0 verify failed: rootfs LEB missing after write");
    return 0;
}

/* Kernel-equivalent structural audit of ubi0 as it lies on the flash right
 * now, strictly read-only. Every rule below is the rule the attach code
 * (drivers/mtd/ubi io.c validate_ec_hdr/validate_vid_hdr, vtbl.c check_av)
 * enforces, plus the LEB coverage a static rootfs needs to mount. This is
 * the diagnosis channel for an operator who cannot attach TTL: the browser
 * reads out exactly what the kernel will dislike about the current image. */
int bw_sg350h_audit(const struct bw_port *p,void *work,size_t work_bytes,
                    struct bw_ubi_audit *a,char error[BW_ERROR_SIZE]) {
    uint8_t bad[SG_BAD_BYTES],seen[SG_BAD_BYTES];
    uint8_t vtbl[UBI_VTBL_SIZE],*buf=work;
    uint32_t k,good=0,lphys=0,seq0=0,seq1=0;
    int rec0,rec1,r;
    if(error)error[0]=0;
    if(!a)return bw_fail(error,"audit needs an output record");
    bw_zero(a,sizeof(*a));
    if(!p||!buf||work_bytes<UBI_PEB_SIZE||!p->read||!p->is_bad)
        return bw_fail(error,"audit needs flash read and a 128 KiB buffer");
    bw_zero(bad,sizeof(bad));
    for(k=0;k<SG_UBI_PEBS;k++) {
        int b=p->is_bad(p->context,sg_peb_at(k));
        if(b<0)return bw_fail(error,"UBI bad-block query failed");
        if(b)bad[k>>3]|=(uint8_t)(1u<<(k&7u));else good++;
        if((k&255u)==0)sg_step(p,k,"ubi-audit");
    }
    a->good_pebs=good;
    r=sg_find_layout(p,bad,buf,&lphys,&seq0,0,error);
    if(r<0)return -1;
    if(r>0) {a->why="no UBI image on ubi0";return 0;}
    a->layouts=1;a->image_seq=seq0;
    if(sg_read_peb(p,lphys,buf,error))return -1;
    bw_copy(vtbl,buf+UBI_DATA_OFFSET,UBI_VTBL_SIZE);
    rec0=sg_vtbl_find(vtbl,"rootfs");
    rec1=sg_vtbl_find(vtbl,"rootfs_data");
    if(rec0!=0||rec1<0) {a->why="volume table does not name rootfs/rootfs_data";return 0;}
    a->vtbl_ok=1;
    a->rootfs_pebs=bw_be32(vtbl+(size_t)rec0*UBI_VTBL_RECORD);
    a->data_pebs=bw_be32(vtbl+(size_t)rec1*UBI_VTBL_RECORD);
    a->rootfs_static=vtbl[(size_t)rec0*UBI_VTBL_RECORD+12]==UBI_STATIC;
    a->data_dynamic=vtbl[(size_t)rec1*UBI_VTBL_RECORD+12]==UBI_DYNAMIC;
    r=sg_find_layout(p,bad,buf,&lphys,&seq1,1,error);
    if(r<0)return -1;
    if(!r) {a->layouts=2;a->seq_match=(seq1==seq0);}
    if(a->rootfs_pebs>SG_UBI_PEBS) {a->why="volume table claims more PEBs than the partition";return 0;}
    bw_zero(seen,sizeof(seen));
    for(k=0;k<SG_UBI_PEBS;k++) {
        uint32_t phys,vol,lnum,used;
        if(sg_is_bad(bad,k))continue;
        phys=sg_peb_at(k);
        if(p->read(p->context,phys,buf,2*UBI_PAGE_SIZE)) {a->unread++;continue;}
        if(bw_be32(buf)!=0x55424923u) {a->no_ec++;continue;}
        if(buf[4]!=1u||bw_be32(buf+16)!=UBI_VID_OFFSET||
           bw_be32(buf+20)!=UBI_DATA_OFFSET||bw_crc32_ubi(buf,60)!=bw_be32(buf+60)) {
            a->ec_bad++;continue;
        }
        if(bw_be32(buf+24)!=seq0) {a->seq_bad++;continue;}
        /* A PEB whose VID magic is not "UBI!" has no VID header at all: an
         * erased/free block that only carries its EC header (the kernel
         * treats it as free too). Counting nothing here leaves it in
         * free_pebs by subtraction, and it must not fall through to the
         * volume parsing below, which would read garbage as vol_id. Only a
         * PRESENT but corrupt VID header is vid_bad. */
        if(bw_be32(buf+UBI_VID_OFFSET)!=0x55424921u)continue;
        if(!sg_vid_ok(buf+UBI_VID_OFFSET)) {a->vid_bad++;continue;}
        vol=bw_be32(buf+UBI_VID_OFFSET+8);
        lnum=bw_be32(buf+UBI_VID_OFFSET+12);
        if(vol==UBI_LAYOUT_ID) {a->layout_pebs++;continue;}
        if((int)vol==rec0) {
            uint32_t ds=bw_be32(buf+UBI_VID_OFFSET+20);
            used=bw_be32(buf+UBI_VID_OFFSET+24);
            if(!a->used_ebs_min||used<a->used_ebs_min)a->used_ebs_min=used;
            if(used>a->used_ebs_max)a->used_ebs_max=used;
            /* io.c validate_vid_hdr, the static-volume data_size rules that
             * reject attach with -EINVAL "bad data_size": every LEB before
             * used_ebs-1 carries a full LEB of data, only the last one may
             * be partial. A shrunk incremental flash violates exactly this. */
            if(a->rootfs_static&&used) {
                if(lnum+1<used&&ds!=UBI_LEB_SIZE)a->rootfs_badsize++;
                else if(lnum+1==used&&(!ds||ds>UBI_LEB_SIZE))a->rootfs_badsize++;
            }
            if(lnum>=a->rootfs_pebs) {a->rootfs_stale++;continue;}
            if(lnum>a->rootfs_highest)a->rootfs_highest=lnum;
            if(seen[lnum>>3]&(uint8_t)(1u<<(lnum&7u)))a->rootfs_dups++;
            else {seen[lnum>>3]|=(uint8_t)(1u<<(lnum&7u));a->rootfs_found++;}
            continue;
        }
        if((int)vol==rec1) {a->overlay_found++;continue;}
        a->alien++;
    }
    for(k=0;k<a->rootfs_pebs;k++)if(!(seen[k>>3]&(uint8_t)(1u<<(k&7u))))a->rootfs_holes++;
    a->free_pebs=a->good_pebs-(a->layout_pebs+a->rootfs_found+a->rootfs_stale+
                               a->overlay_found+a->no_ec+a->ec_bad+a->seq_bad+
                               a->vid_bad+a->alien+a->unread);
    /* The verdict, check_av by check_av. */
    if(a->layouts<2)a->why="layout volume copy missing";
    else if(!a->seq_match)a->why="layout copies disagree on image_seq";
    else if(!a->vtbl_ok)a->why="volume table unreadable";
    else if(!a->rootfs_static||!a->data_dynamic)
        a->why="volume types disagree with the ZWRT writer (static rootfs + dynamic rootfs_data)";
    else if(a->rootfs_stale)a->why="rootfs LEB beyond the reserved range (check_av error 1)";
    else if(a->used_ebs_max>a->rootfs_pebs)a->why="rootfs used_ebs beyond reserved (check_av error 4)";
    else if(a->rootfs_dups)a->why="duplicate rootfs lnum";
    else if(a->rootfs_badsize)a->why="rootfs static LEB partial before used_ebs-1 (validate_vid_hdr: bad data_size)";
    else if(a->rootfs_holes)a->why="rootfs LEB hole: attach survives but squashfs mount will fail";
    return 0;
}
/* Reflash rootfs in place and wipe the overlay, touching only the PEBs that
 * carry data. The volume table, the image_seq and every free PEB stay as they
 * are, so the next attach finds no foreign sequence and does not erase the
 * whole device: this is what ubirmvol + ubimkvol + ubiupdatevol costs on the
 * stock system (the rootfs LEBs plus the mapped overlay LEBs, not all 1688).
 * rootfs is static and keeps its old reserved_pebs; a smaller squashfs pads
 * the tail with 0xFF, which squashfs never reads (bytes_used decides).
 * Fastmap PEBs are dropped so attach falls back to a full scan and rebuilds
 * the mapping from the headers written below.
 * 0 = done, 1 = cannot (caller rebuilds), -1 = error. */
static int sg_clear_overlay(const uint8_t *root,size_t root_len,
                            const struct bw_port *p,uint8_t *buf,
                            const uint8_t *map,uint32_t good,
                            char error[BW_ERROR_SIZE]) {
    uint8_t vtbl[UBI_VTBL_SIZE];
    uint32_t lphys=0,lseq=0,old_pebs,data_pebs,new_pebs,k,seen=0;
    int rec0,rec1,r;
    unsigned j;
    r=sg_find_layout(p,map,buf,&lphys,&lseq,0,error);
    if(r<0)return -1;
    if(r>0)return 1;                /* no table: caller rebuilds */
    if(sg_read_peb(p,lphys,buf,error))return -1;
    bw_copy(vtbl,buf+UBI_DATA_OFFSET,UBI_VTBL_SIZE);
    rec0=sg_vtbl_find(vtbl,"rootfs");
    rec1=sg_vtbl_find(vtbl,"rootfs_data");
    if(rec0!=0||rec1<0)return 1;
    old_pebs=bw_be32(vtbl+(size_t)rec0*UBI_VTBL_RECORD);
    data_pebs=bw_be32(vtbl+(size_t)rec1*UBI_VTBL_RECORD);
    new_pebs=(uint32_t)((root_len+UBI_LEB_SIZE-1)/UBI_LEB_SIZE);
    if(!old_pebs||!data_pebs||!new_pebs||new_pebs>old_pebs)return 1;
    /* The table must describe exactly the image we are about to write. A
     * table produced by the running system (ubimkvol dynamic rootfs) or by a
     * different UBI layout is NOT reusable: rebuilding is the only shape the
     * kernel will attach. This is the automatic fallback for an operator who
     * did not tick 强制擦除重建. */
    r=sg_table_compatible(p,vtbl,rec0,rec1,good,map,buf,lseq,error);
    if(r<0)return -1;
    if(!r)return 1;
    if(sg_read_peb(p,lphys,buf,error))return -1;  /* restore the PEB buffer */
    for(k=0;k<SG_UBI_PEBS;k++) {
        uint32_t phys,lnum=0;int kind;
        if(sg_is_bad(map,k))continue;
        phys=sg_peb_at(k);
        kind=sg_kind(p,phys,buf,rec0,rec1,old_pebs,data_pebs,&lnum,error);
        if(kind<0)return -1;
        if(kind==SG_FASTMAP||kind==SG_OVERLAY) {
            /* Fastmap goes first so attach scans headers instead of trusting a
             * map whose overlay LEBs are about to disappear. */
            if(sg_free_peb(p,phys,buf,lseq,error))return -1;
        } else if(kind==SG_ROOTFS) {
            if(sg_erase(p,phys,error))return -1;
            for(j=0;j<UBI_PEB_SIZE;j++)buf[j]=0xff;
            ec_header(buf,lseq);
            if(lnum<new_pebs) {
                size_t done=(size_t)lnum*UBI_LEB_SIZE;
                uint32_t chunk=(uint32_t)(root_len-done);
                if(chunk>UBI_LEB_SIZE)chunk=UBI_LEB_SIZE;
                if(new_pebs<old_pebs&&lnum==new_pebs-1) {
                    /* Kernel rule (io.c validate_vid_hdr): a static LEB that
                     * is not the volume's last (lnum < used_ebs-1) must
                     * carry a full LEB of data. A shrunk rootfs puts its
                     * real last LEB in the MIDDLE of the reserved range, so
                     * pad it to a full LEB with 0xFF -- squashfs stops at
                     * bytes_used and never reads the pad. Writing the bare
                     * chunk here is exactly the "bad data_size" -EINVAL
                     * that bricked incremental flashes. */
                    bw_copy(buf+UBI_DATA_OFFSET,root+done,chunk);
                    vid_header(buf+UBI_VID_OFFSET,lseq,(uint32_t)rec0,lnum,
                               UBI_STATIC,UBI_LEB_SIZE,old_pebs,
                               bw_crc32_ubi(buf+UBI_DATA_OFFSET,UBI_LEB_SIZE),0);
                } else {
                    vid_header(buf+UBI_VID_OFFSET,lseq,(uint32_t)rec0,lnum,
                               UBI_STATIC,chunk,old_pebs,
                               bw_crc32_ubi(root+done,chunk),0);
                    bw_copy(buf+UBI_DATA_OFFSET,root+done,chunk);
                }
            } else {
                /* Pad a shrunk rootfs: a static volume needs every LEB valid. */
                vid_header(buf+UBI_VID_OFFSET,lseq,(uint32_t)rec0,lnum,UBI_STATIC,
                           UBI_LEB_SIZE,old_pebs,
                           bw_crc32_ubi(buf+UBI_DATA_OFFSET,UBI_LEB_SIZE),0);
            }
            if(write_pages(p,phys,buf,UBI_PEB_SIZE/UBI_PAGE_SIZE,error))return -1;
            seen++;
        }
        if((k&15u)==0)sg_step(p,k,"ubi-wipe");
    }
    if(seen!=old_pebs)return 1;     /* a rootfs LEB is missing: rebuild */
    sg_step(p,SG_UBI_PEBS,"ubi-wipe");
    return 0;
}
/* "清空配置": drop the overlay without touching anything else. Every PEB that
 * carries a rootfs_data LEB (and any fastmap PEB that still maps it) is erased
 * and left with a bare EC header; rootfs, the volume table, kernel1 and the
 * free PEBs are never written. The volume record keeps its reserved_pebs, so
 * the kernel finds an empty dynamic volume on the next rw mount and formats a
 * fresh UBIFS in it -- the same end state factoryreset leaves behind, at the
 * cost of the blocks the overlay actually used instead of a 211 MiB rebuild. */
int bw_sg350h_clear_overlay(const struct bw_port *p,void *work,size_t work_bytes,
                            uint32_t *dropped,char error[BW_ERROR_SIZE]) {
    uint8_t vtbl[UBI_VTBL_SIZE],bad[SG_BAD_BYTES];
    uint8_t *buf=work;
    uint32_t good=0,lphys=0,lseq=0,rootfs_pebs,data_pebs,k;
    int rec0,rec1,r;
    if(error)error[0]=0;
    if(dropped)*dropped=0;
    if(!p||!buf||work_bytes<UBI_PEB_SIZE||!p->is_bad||!p->read||!p->erase||
       !p->write_page)
        return bw_fail(error,"overlay clear needs read/erase/write and a 128 KiB buffer");
    if(sg_scan(p,bad,&good,buf,error))return -1;
    r=sg_find_layout(p,bad,buf,&lphys,&lseq,0,error);
    if(r<0)return -1;
    if(r>0)return bw_fail(error,"ubi0 has no volume table: nothing to clear");
    if(sg_read_peb(p,lphys,buf,error))return -1;
    bw_copy(vtbl,buf+UBI_DATA_OFFSET,UBI_VTBL_SIZE);
    rec0=sg_vtbl_find(vtbl,"rootfs");
    rec1=sg_vtbl_find(vtbl,"rootfs_data");
    if(rec0<0||rec1<0)
        return bw_fail(error,"ubi0 has no rootfs_data volume: this is not a ZWRT system");
    rootfs_pebs=bw_be32(vtbl+(size_t)rec0*UBI_VTBL_RECORD);
    data_pebs=bw_be32(vtbl+(size_t)rec1*UBI_VTBL_RECORD);
    for(k=0;k<SG_UBI_PEBS;k++) {
        uint32_t phys,lnum=0;int kind;
        if(sg_is_bad(bad,k))continue;
        phys=sg_peb_at(k);
        kind=sg_kind(p,phys,buf,rec0,rec1,rootfs_pebs,data_pebs,&lnum,error);
        if(kind<0)return -1;
        if(kind==SG_FASTMAP||kind==SG_OVERLAY) {
            if(sg_free_peb(p,phys,buf,lseq,error))return -1;
            (*dropped)++;
        }
        if((k&15u)==0)sg_step(p,k,"ubi-clear");
    }
    /* The table is never written here, so it must still parse. A failure means
     * the device is not what this pass just read and the caller must not claim
     * success. */
    r=sg_find_layout(p,bad,buf,&lphys,&lseq,0,error);
    if(r)return bw_fail(error,"ubi0 readback failed: layout volume missing");
    return 0;
}
/* Compact slot write: logical block k into the k-th good block from `base`,
 * exactly what `nand read` walks back. Spare blocks keep their old content. */
static int sg_kernel(const struct bw_port *p,uint32_t base,const uint8_t *d,size_t n,
                     uint8_t *scratch,char error[BW_ERROR_SIZE]) {
    uint32_t blocks,off,placed=0,guard=0,page;
    if(n<512||n>(uint32_t)BW_SG350H_KERNEL1_SIZE)
        return bw_fail(error,"kernel slot image length invalid");
    blocks=(uint32_t)((n+BW_ERASE_SIZE-1)/BW_ERASE_SIZE);
    off=base;
    while(placed<blocks&&guard++<(BW_SG350H_KERNEL1_SIZE/BW_ERASE_SIZE)) {
        int b=p->is_bad(p->context,off);
        size_t at;
        if(b<0)return bw_fail(error,"kernel1 bad-block query failed");
        if(b){off+=BW_ERASE_SIZE;continue;}
        at=(size_t)placed*BW_ERASE_SIZE;
        if(p->erase(p->context,off))return bw_fail(error,"kernel1 erase failed");
        for(page=0;page<BW_ERASE_SIZE;page+=BW_PAGE_SIZE) {
            size_t o=at+page,z=o<n?n-o:0;unsigned j;
            if(z>BW_PAGE_SIZE)z=BW_PAGE_SIZE;
            if(z==BW_PAGE_SIZE) {
                if(p->write_page(p->context,off+page,d+o))
                    return bw_fail(error,"kernel1 write failed");
            } else {
                for(j=0;j<BW_PAGE_SIZE;j++)scratch[j]=0xff;
                bw_copy(scratch,d+o,z);
                if(p->write_page(p->context,off+page,scratch))
                    return bw_fail(error,"kernel1 write failed");
            }
        }
        placed++;off+=BW_ERASE_SIZE;
        if((placed&7u)==0) {
            if(p->watchdog)p->watchdog(p->context);
            if(p->progress)p->progress(p->context,"kernel",placed,blocks);
        }
    }
    if(placed<blocks)return bw_fail(error,"kernel1 has too few good blocks");
    if(p->progress)p->progress(p->context,"kernel",blocks,blocks);
    return 0;
}
int bw_sg350h_install(const void *pkg,size_t pkg_len,const struct bw_result *r,
                      uint32_t flags,const struct bw_port *p,void *work,size_t work_bytes,
                      char error[BW_ERROR_SIZE]) {
    const uint8_t *root;
    const struct bw_span *kr;
    uint8_t bad[SG_BAD_BYTES];
    uint8_t *buf=work;
    uint32_t good=0;
    int rc;
    (void)pkg_len;
    if(error)error[0]=0;
    if(!pkg||!r||!p||!buf||work_bytes<UBI_PEB_SIZE)
        return bw_fail(error,"SG350H install needs a 128 KiB work buffer");
    /* RAM-only image (no squashfs member): write the slot and leave ubi0
     * untouched, so the unit reboots into the initramfs and its own
     * sysupgrade builds the UBI once, on the device, with ubiformat. */
    if(!r->root_generated) {
        if(r->count<1)return bw_fail(error,"SG350H slot plan is empty");
        kr=&r->writes[0];
        if(sg_kernel(p,kr->offset,(const uint8_t *)pkg+kr->data_offset,
                     (size_t)kr->length,buf,error))return -1;
        if(p->progress)p->progress(p->context,"complete",1,1);
        return 0;
    }
    if(r->count<2||r->root_source_length<4)
        return bw_fail(error,"SG350H plan is incomplete/has no raw squashfs root");
    root=(const uint8_t *)pkg+r->root_source_offset;
    kr=&r->writes[1];
    if(!bw_equal(root,"hsqs",4))return bw_fail(error,"root is not a squashfs image");
    if(sg_scan(p,bad,&good,buf,error))return -1;
    if((uint32_t)((r->root_source_length+UBI_LEB_SIZE-1)/UBI_LEB_SIZE)+2>=good)
        return bw_fail(error,"rootfs does not fit the good PEBs of ubi0");
    /* Healthy table with room for the new squashfs: rewrite the rootfs LEBs in
     * place and free every mapped overlay LEB, exactly the PEBs ubirmvol +
     * ubiupdatevol would touch. Any other shape falls back to a full build --
     * and so does a table the operator declared suspect with 强制擦除重建. */
    if(flags&BW_INSTALL_FORCE_REBUILD) {
        if(sg_build(root,(size_t)r->root_source_length,p,buf,bad,good,error))
            return -1;
    } else {
        rc=sg_clear_overlay(root,(size_t)r->root_source_length,p,buf,bad,good,error);
        if(rc<0)return -1;
        /* rc>0 = the existing table is not the layout we write (ZWRT's own
         * ubimkvol table, one layout copy, mixed image_seq, ...). Rebuild the
         * whole device instead of leaving a UBI image the kernel cannot
         * attach: this is the "勾选强制擦除重建" result, reached automatically. */
        if(rc>0&&sg_build(root,(size_t)r->root_source_length,p,buf,bad,good,error))
            return -1;
    }
    /* Kernel-side readback: both layout copies, consistent types and a real
     * rootfs LEB. Without this, a 1.4 tar package (rootfs only in ubi0) would
     * report success and then reboot-loop forever. */
    if(sg_verify(p,bad,root,(size_t)r->root_source_length,buf,error))return -1;
    if(sg_kernel(p,kr->offset,(const uint8_t *)pkg+kr->data_offset,
                 (size_t)kr->length,buf,error))return -1;
    if(p->progress)p->progress(p->context,"complete",1,1);
    return 0;
}
