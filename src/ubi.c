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
int bw_ubi_plan_init(struct bw_ubi_plan *pl,const void *root,size_t root_len,
                     uint32_t peb_count,size_t *stream_len,char error[BW_ERROR_SIZE]) {
    uint32_t i;
    if(error)error[0]=0;
    if(stream_len)*stream_len=0;
    if(!pl||!root||!stream_len||root_len<4)return bw_fail(error,"empty squashfs root");
    if(!bw_equal(root,"hsqs",4))return bw_fail(error,"root is not a squashfs image");
    if(!peb_count||peb_count<=UBI_LAYOUT_PEBS+UBI_RESERVE_PEBS+1)
        return bw_fail(error,"UBI partition is too small");
    pl->root=root;pl->root_len=root_len;
    pl->rootfs_pebs=(uint32_t)((root_len+UBI_LEB_SIZE-1)/UBI_LEB_SIZE);
    if(pl->rootfs_pebs>peb_count-UBI_LAYOUT_PEBS-UBI_RESERVE_PEBS-1)
        return bw_fail(error,"rootfs does not fit the UBI partition");
    pl->data_pebs=peb_count-UBI_LAYOUT_PEBS-pl->rootfs_pebs-UBI_RESERVE_PEBS;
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
