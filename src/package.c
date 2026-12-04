/* SPDX-License-Identifier: GPL-2.0-only */
#include "internal.h"
/* Package directory is "sysupgrade-<board id>"; the board id differs between
 * the D840N build and the F7005 layout, so it is composed at run time. */
static void dirname(char out[64],const char *board) {
    const char *s="sysupgrade-";size_t i=0;
    while(*s&&i<63)out[i++]=*s++;
    while(*board&&i<63)out[i++]=*board++;
    out[i]=0;
}
struct member {size_t off,len;};
static int all_zero(const uint8_t *p,size_t n) {while(n--)if(*p++)return 0;return 1;}
static size_t length(const char *p) {size_t n=0;while(p[n])n++;return n;}
static int text(const uint8_t *p,size_t n,const char *s) {return n==length(s)&&bw_equal(p,s,n);}
static int octal(const uint8_t *p,size_t n,size_t *out) {
    size_t i=0,v=0;int digits=0,ended=0;
    for(;i<n;i++) {
        if(p[i]==' '||p[i]==0) {if(digits)ended=1;continue;}
        if(ended||p[i]<'0'||p[i]>'7'||v>(SIZE_MAX-7)/8)return -1;
        v=v*8+(p[i]-'0');digits=1;
    }
    if(!digits)return -1;*out=v;return 0;
}
/* "dir/leaf" without building a string: dir is the layout's package directory
 * (sysupgrade-<board>), leaf one of CONTROL/kernel/dtb/<root_name>. */
static int joined(const uint8_t *p,size_t n,const char *dir,const char *leaf) {
    size_t d=length(dir),l=length(leaf);
    return n==d+1+l&&bw_equal(p,dir,d)&&p[d]=='/'&&bw_equal(p+d+1,leaf,l);
}
static int is_dir(const uint8_t *p,size_t n,const char *dir) {
    size_t d=length(dir);
    return (n==d&&bw_equal(p,dir,d))||(n==d+1&&bw_equal(p,dir,d)&&p[d]=='/');
}
static int tar(const uint8_t *p,size_t n,int system,const char *dir,const char *rootname,
               struct member m[4],char *error) {
    static const char *boot[3]={"CONTROL","uboot.bin","sha256sums"};
    size_t pos=0;unsigned seen=0,seen_dir=0;const unsigned count=system?4:3;
    while(pos<=n && n-pos>=512) {
        const uint8_t *h=p+pos;size_t sum=0,saved,size,i,namelen;unsigned j;
        if(all_zero(h,512)) {
            if(n-pos<1024||!all_zero(h,n-pos))return bw_fail(error,"truncated/concatenated tar end");
            /* D5 kernel+dtb-only packages may omit root; CONTROL/kernel/dtb
             * are always mandatory. */
            if(system ? ((seen&11u)!=11u) : (seen!=((1u<<count)-1)))
                return bw_fail(error,"missing archive member");
            return 0;
        }
        for(i=0;i<512;i++)sum+=i>=148&&i<156?' ':h[i];
        if(octal(h+148,8,&saved)||saved!=sum)return bw_fail(error,"tar header checksum mismatch");
        if(!bw_equal(h+257,"ustar",5)||!(h[262]==0||h[262]==' ')||!all_zero(h+345,155)||!all_zero(h+157,100))
            return bw_fail(error,"unsupported tar format/prefix/link (no PAX/GNU extensions)");
        for(namelen=0;namelen<100&&h[namelen];namelen++){}
        if(namelen==100||!all_zero(h+namelen,100-namelen)||octal(h+124,12,&size))
            return bw_fail(error,"invalid tar name/size");
        pos+=512;if(size>n-pos)return bw_fail(error,"truncated archive payload");
        if(system && is_dir(h,namelen,dir)) {
            if(seen_dir++||h[156]!='5'||size)return bw_fail(error,"duplicate/invalid archive directory");
        } else {
            if(system) {
                /* Upstream sysupgrade-tar.sh names the root member "root";
                 * bench/release packages use rootfs.ubi. Accept both so the
                 * stock sysupgrade.bin can be uploaded without repacking. */
                if(joined(h,namelen,dir,"CONTROL"))j=0;
                else if(joined(h,namelen,dir,"kernel"))j=1;
                else if(joined(h,namelen,dir,"dtb"))j=2;
                else if(joined(h,namelen,dir,rootname)||
                        joined(h,namelen,dir,"root"))j=3;
                else j=count;
            } else for(j=0;j<count;j++)if(text(h,namelen,boot[j]))break;
            if(j==count)return bw_fail(error,"unexpected archive member/path");
            if(h[156]!='0'&&h[156]!=0)return bw_fail(error,"archive member is not a regular file");
            if(seen&(1u<<j))return bw_fail(error,"duplicate archive member");
            if(!size)return bw_fail(error,"empty archive member");
            if(j==0&&size>4096)return bw_fail(error,"CONTROL exceeds 4096 bytes");
            if(!system&&j==2&&size>512)return bw_fail(error,"sha256sums exceeds limit");
            seen|=1u<<j;m[j].off=pos;m[j].len=size;
        }
        if(size>SIZE_MAX-511)return bw_fail(error,"archive size overflow");
        i=(size+511)&~(size_t)511;
        if(i>n-pos||!all_zero(p+pos+size,i-size))return bw_fail(error,"truncated/nonzero tar padding");
        pos+=i;
    }
    return bw_fail(error,"tar has no complete end marker");
}
static int fwtool(const uint8_t *p,size_t n,uint32_t layout,size_t *end,char *error) {
    unsigned chunks=0;
    while(n>=16 && ++chunks<=4) {
        const uint8_t *h=p+n-16;uint32_t size=bw_be32(h+12);size_t start;
        if(bw_be32(h)!=0x46577830||size<16||size>n||!all_zero(h+9,3))return bw_fail(error,"missing/invalid fwtool trailer");
        if((bw_crc32(p,n-16)^0xffffffffu)!=bw_be32(h+4))return bw_fail(error,"fwtool CRC mismatch");
        start=n-size;
        if(h[8]==1) {
            if(size<24||!all_zero(p+start,8)||bw_json_metadata(p+start+8,size-24,layout,error))return bw_fail(error,error[0]?error:"invalid fwtool metadata header");
            *end=start;return 0;
        }
        if(h[8]!=0||size>65536)return bw_fail(error,"unsupported fwtool signature chunk");
        /* A signature chunk's CRC is checked, NOT its authenticity. */
        n=start;
    }
    return bw_fail(error,"missing fwtool metadata");
}
static int kernel(const uint8_t *p,size_t n,char *error) {
    uint8_t head[64];
    /* FIT (.itb) is a container, not a 64-byte-headed image: dispatch on the
     * FDT magic before the legacy checks. The D840N/F7005 production format
     * stays legacy uImage and is validated exactly as before. */
    if(n>=4&&bw_be32(p)==0xd00dfeed)return bw_fit_check(p,n,error);
    if(n<82||bw_be32(p)!=0x27051956||bw_be32(p+12)!=n-64)return bw_fail(error,"invalid/truncated uImage size");
    if(bw_be32(p+16)!=0x80200000||bw_be32(p+20)!=0x80200000||!bw_equal(p+28,(uint8_t[]){5,22,2,1},4))
        return bw_fail(error,"wrong uImage load/entry/type");
    bw_copy(head,p,64);bw_zero(head+4,4);
    if(bw_crc32(head,64)!=bw_be32(p+4))return bw_fail(error,"uImage header CRC mismatch");
    if(bw_crc32(p+64,n-64)!=bw_be32(p+24))return bw_fail(error,"uImage data CRC mismatch");
    if(!bw_equal(p+64,(uint8_t[]){0x1f,0x8b,8},3)||(p[67]&0xe0))return bw_fail(error,"invalid gzip kernel header");
    return 0;
}
/* SG350H/SG351 kernel slot: 480-byte ZTE container, FIT at +0x1e0. The header
 * carries the FIT total size (LE32 @84) and offset (LE32 @92); both are
 * checked so a truncated member cannot be flashed. */
static int zte_slot(const uint8_t *p,size_t n,size_t *ofs_out,size_t *len_out,char *error) {
    uint32_t ofs,total;
    if(n<512)return bw_fail(error,"kernel member too small for the ZTE slot header");
    if(bw_be32(p)!=0x99999999u||bw_be32(p+4)!=0x44444444u||
       bw_be32(p+8)!=0x55555555u||bw_be32(p+12)!=0xaaaaaaaau)
        return bw_fail(error,"kernel member has no ZTE slot magic");
    ofs=bw_le32(p+92);total=bw_le32(p+84);
    if(ofs!=480u||total<8u||(uint64_t)ofs+total>n)
        return bw_fail(error,"kernel slot FIT offset/size is out of range");
    if(bw_be32(p+ofs)!=0xd00dfeed)
        return bw_fail(error,"kernel slot does not carry a FIT");
    *ofs_out=ofs;*len_out=total;
    return 0;
}
static void span(struct bw_span *s,const uint8_t *p,struct member m,const char *name,uint32_t off,uint32_t cap) {
    bw_zero(s,sizeof(*s));s->data_offset=m.off;s->length=m.len;s->offset=off;s->capacity=cap;
    bw_copy(s->name,name,length(name)+1);bw_sha256(p+m.off,m.len,s->sha256);
}
static int validate(const void *v,size_t n,const char *base,uint32_t layout,struct bw_result *out,char error[BW_ERROR_SIZE],int check_base) {
    const uint8_t *p=v;struct member m[4];struct bw_result r;size_t end=n;int system;
    const struct bw_layout_info *li;char dir[64],control[40];
    if(error)error[0]=0;
    if(!p||!out||!error)return -1;
    bw_zero(out,sizeof(*out));bw_zero(m,sizeof(m));bw_zero(&r,sizeof(r));
    li=bw_layout_info(layout);
    if(!li)return bw_fail(error,"unsupported partition layout id");
    if(check_base&&(!base||!bw_hex64(base)||!li->base_sha256[0]||!bw_string(base,li->base_sha256)))
        return bw_fail(error,"unknown/unadapted installed U-Boot code base");
    if(n<1536||n>BW_MAX_UPLOAD)return bw_fail(error,"upload length outside fixed limits");
    dirname(dir,li->board);
    /* SG350H also takes the single-slot ZTE image the vendor tool produces:
     * 480-byte container + FIT (+ squashfs at rootfs_ofs). Without a squashfs
     * it is an initramfs image: the slot is written and ubi0 is left alone.
     * On the vendor table that slot is kernel0, because zxboot starts it
     * first (BootImageNum=0); on ZWRT it is kernel1. */
    if((layout==BW_LAYOUT_SG350H||layout==BW_LAYOUT_SG350H_STOCK)&&
       n>=512&&bw_be32(p)==0x99999999u) {
        uint32_t foff=bw_le32(p+92),fsz=bw_le32(p+84);
        uint32_t roff=bw_le32(p+100),rsz=bw_le32(p+108),tot=bw_le32(p+104);
        uint32_t koff=layout==BW_LAYOUT_SG350H_STOCK?BW_SG350H_STOCK_KERNEL0_OFFSET:
                                                    BW_SG350H_KERNEL1_OFFSET;
        uint32_t kcap=layout==BW_LAYOUT_SG350H_STOCK?BW_SG350H_STOCK_KERNEL0_SIZE:
                                                    BW_SG350H_KERNEL1_SIZE;
        struct member km,rm;
        const uint8_t *dtb;size_t dl;
        if(n>kcap)return bw_fail(error,"ZTE slot image exceeds the kernel slot");
        if(foff!=480u||fsz<8u||(uint64_t)foff+fsz>n)
            return bw_fail(error,"ZTE slot FIT offset/size is out of range");
        if(rsz) {
            if(roff<foff+fsz||(uint64_t)roff+rsz>n||tot>n)
                return bw_fail(error,"ZTE slot rootfs offset/size is out of range");
            if(!bw_equal(p+roff,"hsqs",4))
                return bw_fail(error,"ZTE slot has no squashfs root");
        } else if(roff||tot>n) {
            return bw_fail(error,"ZTE slot initramfs image has a bad size field");
        }
        if(bw_be32(p+foff)!=0xd00dfeed)
            return bw_fail(error,"ZTE slot FIT magic missing");
        if(bw_fit_check(p+foff,fsz,error))return -1;
        if(bw_fit_dtb(p+foff,fsz,&dtb,&dl,error))return -1;
        if(dl>0x100000u)
            return bw_fail(error,"embedded DTB exceeds partition capacity");
        if(bw_fdt_layout(dtb,dl,layout,error))return -1;
        km.off=0;km.len=n;
        r.kind=BW_SYSTEM;r.layout=layout;r.package_bytes=n;
        if(rsz) {
            rm.off=roff;rm.len=rsz;
            r.root_generated=1;r.root_source_offset=roff;r.root_source_length=rsz;
            span(&r.writes[0],p,rm,"rootfs.ubi",BW_SG350H_UBICONCAT0_OFFSET,
                 BW_SG350H_UBI_SIZE);
            span(&r.writes[1],p,km,"kernel1",koff,kcap);
            r.count=2;
            r.writes[0].length=bw_ubi_length(rsz,BW_SG350H_UBI_SIZE/BW_ERASE_SIZE);
            r.writes[0].data_offset=0;
            bw_zero(r.writes[0].sha256,sizeof(r.writes[0].sha256));
        } else {
            r.root_generated=0;
            span(&r.writes[0],p,km,layout==BW_LAYOUT_SG350H_STOCK?"kernel0":"kernel1",
                 koff,kcap);
            r.count=1;
        }
        bw_sha256(p,n,r.package_sha256);bw_copy(out,&r,sizeof(r));return 0;
    }
    system=bw_equal(p,dir,length(dir));
    if(system&&fwtool(p,n,layout,&end,error))return -1;
    if(tar(p,end,system,dir,li->root_name,m,error))return -1;
    r.kind=BW_SYSTEM;r.layout=layout;r.package_bytes=n;
    /* No table accepts a U-Boot payload: D840N V13 keeps the env in the boot
     * partition, F7005 is covered by secure boot and SG350H's BTL/stage2 lives
     * in the read-only boot partition. */
    if(!system)return bw_fail(error,"U-Boot updates are not supported");
    if(system) {
        size_t at=0;const char *pre="BOARD=",*b=li->board;
        int root_ubi,root_sqfs;
        while(*pre)control[at++]=*pre++;while(*b)control[at++]=*b++;control[at++]='\n';control[at]=0;
        if(!text(p+m[0].off,m[0].len,control))return bw_fail(error,"wrong system CONTROL board");
        /* A stock sysupgrade.bin carries a raw squashfs "root"; the released
         * recovery package carries a prebuilt UBI container. Both are accepted:
         * bw_execute() streams rootfs.ubi PEB by PEB while writing. */
        root_ubi=m[3].len>=4&&bw_be32(p+m[3].off)==0x55424923u;
        root_sqfs=m[3].len>=4&&bw_equal(p+m[3].off,"hsqs",4);
        if(!root_ubi&&!root_sqfs)
            return bw_fail(error,"root is neither a UBI image nor squashfs");
        if(root_ubi&&(m[3].len<BW_ERASE_SIZE||(m[3].len&(BW_ERASE_SIZE-1u))))
            return bw_fail(error,"rootfs.ubi is not a PEB-aligned UBI image");
        r.root_generated=root_sqfs?1u:0u;
        r.root_source_offset=m[3].off;
        r.root_source_length=m[3].len;
        if(layout==BW_LAYOUT_F7005) {
            if(m[1].len>0x1000000||m[3].len>li->root_capacity)
                return bw_fail(error,"image exceeds fixed partition capacity");
        } else if(layout==BW_LAYOUT_SG350H) {
            /* One 32 MiB kernel1 slot; the root must fit the whole ubi0, i.e.
             * both concat halves (211 MiB) even though it is written in two
             * physical ranges. */
            if(m[1].len>BW_SG350H_KERNEL1_SIZE||m[2].len>0x100000||
               m[3].len>BW_SG350H_UBI_SIZE)
                return bw_fail(error,"image exceeds fixed partition capacity");
        } else if(layout==BW_LAYOUT_SG350H_STOCK) {
            /* Vendor firmware: kernel0 and kernel1 are 32 MiB slots holding a
             * 480-byte ZTE header plus a FIT; the DTB is one image inside that
             * FIT. The system itself is spread over osgi0/osgi1/plugin_data,
             * so the root member has no single capacity to check yet. */
            if(m[1].len>BW_SG350H_STOCK_KERNEL0_SIZE||m[2].len>0x100000)
                return bw_fail(error,"image exceeds fixed partition capacity");
        } else {
            if(m[1].len>BW_KERNEL_D840N_CAPACITY||m[2].len>0x100000||
               m[3].len>li->root_capacity)
                return bw_fail(error,"image exceeds fixed partition capacity");
        }
        {
            const uint8_t *fit=p+m[1].off;size_t flen=m[1].len,ofs=0;
            if(layout==BW_LAYOUT_SG350H||layout==BW_LAYOUT_SG350H_STOCK) {
                if(zte_slot(fit,flen,&ofs,&flen,error))return -1;
                fit+=ofs;
            } else if(kernel(fit,flen,error))return -1;
            if(!m[2].len) {
                /* Stock sysupgrade-tar.sh carries kernel+root only. For a FIT
                 * the DTB is embedded in the kernel container; extract it so the
                 * same partition-table validation still runs. */
                const uint8_t *dtb;size_t dtb_len;
                if(bw_be32(fit)!=0xd00dfeed)
                    return bw_fail(error,"missing dtb member");
                if(bw_fit_dtb(fit,flen,&dtb,&dtb_len,error))return -1;
                if(layout!=BW_LAYOUT_F7005&&dtb_len>0x100000u)
                    return bw_fail(error,"embedded DTB exceeds partition capacity");
                m[2].off=(size_t)(dtb-p);m[2].len=dtb_len;
            }
        }
        if(bw_fdt_layout(p+m[2].off,m[2].len,layout,error))return -1;
        if(layout==BW_LAYOUT_SG350H) {
            /* ubi0 spans ubiconcat0+ubiconcat1 with kernel1 in between; the
             * writer maps every logical PEB, so the plan keeps the two real
             * targets and stores the root as "generated". */
            if(!r.root_generated)
                return bw_fail(error,"SG350H needs a raw squashfs root member");
            span(&r.writes[0],p,m[3],"rootfs.ubi",BW_SG350H_UBICONCAT0_OFFSET,
                 BW_SG350H_UBI_SIZE);
            span(&r.writes[1],p,m[1],"kernel1",BW_SG350H_KERNEL1_OFFSET,
                 BW_SG350H_KERNEL1_SIZE);
            r.count=2;
            r.writes[0].length=bw_ubi_length(m[3].len,BW_SG350H_UBI_SIZE/BW_ERASE_SIZE);
            r.writes[0].data_offset=0;
            bw_zero(r.writes[0].sha256,sizeof(r.writes[0].sha256));
            bw_sha256(p,n,r.package_sha256);bw_copy(out,&r,sizeof(r));return 0;
        }
        if(layout==BW_LAYOUT_SG350H_STOCK)
            /* The vendor table is understood and the uploaded DTB has been
             * checked against it, but restoring the stock firmware means
             * writing up to 14 independent partition images (kernel0,
             * usercfg, middleware, wlan, phoneapp0/1, osgi0/1, plugin_data,
             * ...). That multi-image restore format and its writer do not
             * exist yet, so no plan is produced and no erase can be reached
             * from a package. */
            return bw_fail(error,"SG350H vendor partition table recognised; the 14-partition restore writer is not implemented in this build");
        if(layout==BW_LAYOUT_F7005) {
            /* No on-flash DTB slot: the FIT carries the DTB the kernel boots
             * with, and the DTB parsed above is only the layout gate. */
            span(&r.writes[0],p,m[3],li->root_name,li->root_offset,li->root_capacity);
            span(&r.writes[1],p,m[1],"kernel",0x700000u,0x1000000u);r.count=2;
        } else {
            /* D840N V13 table: kernel 16 MiB @0x300000, dtb 1 MiB @0x1300000,
             * root (rootfs.ubi container) 236 MiB @0x1400000. D840N's dtb is
             * a full 1 MiB partition (unlike F7005's kernel-tail slot), so
             * the dtb span capacity is the whole partition. */
            span(&r.writes[0],p,m[3],li->root_name,li->root_offset,li->root_capacity);
            span(&r.writes[1],p,m[2],"dtb",0x1300000u,0x100000u);
            span(&r.writes[2],p,m[1],"kernel",0x300000u,BW_KERNEL_D840N_CAPACITY);r.count=3;
        }
        if(r.root_generated) {
            /* Show the real write size in the confirmation plan; the UBI
             * stream itself is built at execute time. */
            r.writes[0].length=bw_ubi_length(m[3].len,
                                             li->root_capacity/BW_ERASE_SIZE);
            r.writes[0].data_offset=0;
            bw_zero(r.writes[0].sha256,sizeof(r.writes[0].sha256));
        }
    }
    bw_sha256(p,n,r.package_sha256);bw_copy(out,&r,sizeof(r));return 0;
}
int bw_validate(const void *v,size_t n,const char *base,uint32_t layout,struct bw_result *out,char error[BW_ERROR_SIZE]) {
    return validate(v,n,base,layout,out,error,1);
}
/* Runtime upload/confirm path: the U-Boot fingerprint was already classified at
 * the entry gate and shown on the page, so package validation only checks the
 * package structure and target layout. */
int bw_validate_runtime(const void *v,size_t n,uint32_t layout,struct bw_result *out,char error[BW_ERROR_SIZE]) {
    return validate(v,n,0,layout,out,error,0);
}
