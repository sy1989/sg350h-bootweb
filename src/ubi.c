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
static int sg_scan(const struct bw_port *p,uint8_t *map,uint32_t *good,
                   char error[BW_ERROR_SIZE]) {
    uint32_t k;*good=0;bw_zero(map,SG_BAD_BYTES);
    for(k=0;k<SG_UBI_PEBS;k++) {
        int b=p->is_bad(p->context,sg_peb_at(k));
        if(b<0)return bw_fail(error,"UBI bad-block query failed");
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
                            const uint8_t *map,char error[BW_ERROR_SIZE]) {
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
                vid_header(buf+UBI_VID_OFFSET,lseq,(uint32_t)rec0,lnum,UBI_STATIC,
                           chunk,old_pebs,bw_crc32_ubi(root+done,chunk),0);
                bw_copy(buf+UBI_DATA_OFFSET,root+done,chunk);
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
    if(sg_scan(p,bad,&good,error))return -1;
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
    uint32_t good=0,phys=0,seq=0;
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
    if(sg_scan(p,bad,&good,error))return -1;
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
        rc=sg_clear_overlay(root,(size_t)r->root_source_length,p,buf,bad,error);
        if(rc<0)return -1;
        if(rc>0&&sg_build(root,(size_t)r->root_source_length,p,buf,bad,good,error))
            return -1;
    }
    /* Readback: the layout volume must parse and name both volumes. */
    rc=sg_find_layout(p,bad,buf,&phys,&seq,0,error);
    if(rc)return bw_fail(error,"ubi0 readback failed: layout volume missing");
    if(sg_read_peb(p,phys,buf,error))return -1;
    if(sg_vtbl_find(buf+UBI_DATA_OFFSET,"rootfs")!=0||
       sg_vtbl_find(buf+UBI_DATA_OFFSET,"rootfs_data")<0)
        return bw_fail(error,"ubi0 readback failed: volume table mismatch");
    if(sg_kernel(p,kr->offset,(const uint8_t *)pkg+kr->data_offset,
                 (size_t)kr->length,buf,error))return -1;
    if(p->progress)p->progress(p->context,"complete",1,1);
    return 0;
}
