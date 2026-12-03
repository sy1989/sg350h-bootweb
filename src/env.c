/* SPDX-License-Identifier: GPL-2.0-only
 * Repair of the single U-Boot environment block at 0x180000.
 *
 * This deliberately does NOT go through bw_execute(): that path treats the env
 * block as immutable (protected_hash) so a system/uboot package can never
 * overwrite the MAC. Here the block is the target, and the operation is allowed
 * only with BW_CAP_ENV_REPAIR, on a whole 128 KiB block, with readback verify. */
#include "internal.h"
#define ENV_OFF 0x180000u
#define ENV_SIZE 0x20000u
#define SENTINEL_MAC "f4:a2:12:34:56:78"

/* Same 15 variables as mklayer2.sh's V13 template (d840n-ubi): bootcmd's
 * first hop reads bootweb from its own partition (mtd2 @0x200000); kernel/dtb
 * stay raw partitions (no UBI support in the vendor U-Boot); bootargs carry
 * the UBI root semantics and are passed by setenv (FROM_BOOTLOADER adopts a
 * non-empty /chosen bootargs verbatim, and the vendor bootm does not inject
 * vg_bootargs on the custom bootcmd path). This template is written by repair
 * on migrated D840N units (layout 0) and during the migration window (P4 stage 1
 * done, stage 2 pending); pre-migration units still run the archived V11
 * bootweb, so no old-layout template is kept here. ethaddr is appended after
 * ethact, from the block or the token. */
static const char *const template[] = {
    "baudrate=115200",
    "bootcmd=mtd read bootweb 0x98000000 0 0x100000;bootm 0x98000000;"
    "mw.w 0x10d10080 0x0108;mw.w 0x10d1009c 0x0100;mtd read kernel 0x88000000 0 0x800000;"
    "mw.w 0x10d10098 0x0100;ping 192.168.5.112;"
    "mtd read dtb 0x88800000 0 0x100000;"
    "setenv bootargs root=/dev/ubiblock0_0 ubi.mtd=ubi ubi.block=0,rootfs rootfstype=squashfs ro rootwait console=ttyAMA0,115200n8;"
    "bootm 0x88000000 - 0x88800000",
    "bootdelay=1",
    "envver=1",
    "ethact=eth0",
    "ipaddr=192.168.5.200",
    "mtdids=nand0=spi-nand0",
    "mtdparts=spi-nand0:262144k@0x0(whole),2048k@0x0(boot),1024k@0x200000(bootweb),16384k@0x300000(kernel),1024k@0x1300000(dtb),241664k@0x1400000(ubi)",
    "netmask=255.255.255.0",
    "stderr=serial",
    "stdin=serial",
    "stdout=serial",
    "bwsvc=mtd read bootweb 0x98000000 0 0x100000;bootm 0x98000000 serve",
};
static size_t text_len(const char *p) {size_t n=0;while(p[n])n++;return n;}
static int same(const char *a,const char *b) {while(*a&&*a==*b){a++;b++;}return *a==*b;}
static int starts(const char *p,const char *q) {
    while(*q)if(*p++!=*q++)return 0;
    return 1;
}
static int all_byte(const uint8_t *p,size_t n,uint8_t v) {
    while(n--)if(*p++!=v)return 0;
    return 1;
}
/* Value of key in the block, or 0 when absent. */
static const char *value(const uint8_t *blk,const char *key,size_t klen) {
    const char *p=(const char *)blk+4,*end=(const char *)blk+ENV_SIZE;
    while(p<end&&*p) {
        if(starts(p,key)&&p[klen]=='=')return p+klen+1;
        p+=text_len(p)+1;
    }
    return 0;
}
static int mac_valid(const char *s) {
    unsigned i;
    if(!s||text_len(s)<17)return 0;
    for(i=0;i<17;i++) {
        if(i%3==2) {if(s[i]!=':')return 0;}
        else if(!((s[i]>='0'&&s[i]<='9')||(s[i]>='a'&&s[i]<='f')||(s[i]>='A'&&s[i]<='F')))return 0;
    }
    return 1;
}
static unsigned nibble(char c) {
    return (unsigned)(c>='0'&&c<='9'?c-'0':c-'a'+10)&15u;
}
static void mac_from_token(const char *token,char out[18]) {
    static const char hex[]="0123456789abcdef";
    unsigned i;
    out[0]='f';out[1]='4';out[2]=':';out[3]='a';out[4]='2';out[5]=':';
    for(i=0;i<4;i++) {
        out[6+i*3]=(char)hex[nibble(token[i*2])];
        out[7+i*3]=(char)hex[nibble(token[i*2+1])];
        if(i!=3)out[8+i*3]=':';
    }
    out[17]=0;
}
int bw_env_check_at(const struct bw_port *p,uint32_t off,void *work,size_t work_bytes,
                    struct bw_env_status *st,int require_envver,char error[BW_ERROR_SIZE]) {
    uint8_t *buf=work;uint32_t stored;
    if(!p||!p->read||!st||!buf||work_bytes<ENV_SIZE)return bw_fail(error,"env check needs a 128 KiB read buffer");
    if(p->read(p->context,off,buf,ENV_SIZE))return bw_fail(error,"env block read failed");
    bw_zero(st,sizeof(*st));
    if(all_byte(buf,ENV_SIZE,0xff)||all_byte(buf,ENV_SIZE,0x00)) {
        st->needs_repair=1;return 0;
    }
    stored=bw_le32(buf);
    st->crc_stored=stored;st->crc_calc=bw_crc32(buf+4,ENV_SIZE-4);
    st->crc_ok=stored==st->crc_calc;
    {const char *v=value(buf,"envver",6);
     st->version_ok=require_envver?(v&&same(v,"1")):1;}
    {const char *m=value(buf,"ethaddr",7);
     if(m&&text_len(m)>=17)bw_copy(st->ethaddr,m,17);}
    st->needs_repair=!st->crc_ok||!st->version_ok;
    return 0;
}
int bw_env_check(const struct bw_port *p,void *work,size_t work_bytes,
                 struct bw_env_status *st,char error[BW_ERROR_SIZE]) {
    return bw_env_check_at(p,ENV_OFF,work,work_bytes,st,1,error);
}
int bw_env_needs_service(const struct bw_port *p,void *work,size_t work_bytes) {
    struct bw_env_status st;char error[BW_ERROR_SIZE];error[0]=0;
    if(bw_env_check(p,work,work_bytes,&st,error))return 1;	/* unreadable -> fail-safe */
    if(st.needs_repair)return 1;
    if(!st.ethaddr[0]||same(st.ethaddr,SENTINEL_MAC))return 1;
    return 0;
}
int bw_env_repair(const struct bw_port *p,const char *token,void *work,size_t work_bytes,
                  char error[BW_ERROR_SIZE]) {
    uint8_t *buf=work;size_t off=4,i;char mac[18]="";
    if(!p||!p->read||!p->erase||!p->write_page||!buf||work_bytes<ENV_SIZE||!token)
        return bw_fail(error,"env repair needs read/erase/write and a 128 KiB buffer");
    if(!(p->capabilities&BW_CAP_ENV_REPAIR))return bw_fail(error,"env repair gate is locked");
    if(p->read(p->context,ENV_OFF,buf,ENV_SIZE))return bw_fail(error,"env block read failed");
    {const char *m=value(buf,"ethaddr",7);
     if(mac_valid(m)&&(same(m,SENTINEL_MAC)||!starts(m,"f4:a2:")))m=0;
     if(m) {bw_copy(mac,m,17);mac[17]=0;}}
    if(!mac[0])mac_from_token(token,mac);
    bw_zero(buf,ENV_SIZE);
    for(i=0;i<sizeof(template)/sizeof(template[0]);i++) {
        size_t n=text_len(template[i])+1;
        if(off+n+26>=ENV_SIZE)return bw_fail(error,"env template does not fit");
        bw_copy(buf+off,template[i],n);off+=n;
        if(starts(template[i],"ethact=")) {
            bw_copy(buf+off,"ethaddr=",8);bw_copy(buf+off+8,mac,17);
            buf[off+25]=0;off+=26;
        }
    }
    if(off>=ENV_SIZE)return bw_fail(error,"env template does not fit");
    /* crc is little-endian over bytes[4..), matching U-Boot/zrec-envfix. */
    {uint32_t c=bw_crc32(buf+4,ENV_SIZE-4);
     buf[0]=(uint8_t)c;buf[1]=(uint8_t)(c>>8);buf[2]=(uint8_t)(c>>16);buf[3]=(uint8_t)(c>>24);}
    if(p->is_bad&&p->is_bad(p->context,ENV_OFF)!=0)return bw_fail(error,"env block is marked bad");
    if(p->erase(p->context,ENV_OFF))return bw_fail(error,"env block erase failed");
    for(off=0;off<ENV_SIZE;off+=BW_PAGE_SIZE) {
        if(p->write_page(p->context,ENV_OFF+(uint32_t)off,buf+off))return bw_fail(error,"env page write failed");
    }
    /* Full-block readback: prove the whole 128 KiB is what we wrote. */
    if(p->read(p->context,ENV_OFF,buf,ENV_SIZE))return bw_fail(error,"env readback failed");
    {uint32_t stored=bw_le32(buf);
     if(stored!=bw_crc32(buf+4,ENV_SIZE-4))return bw_fail(error,"env readback crc mismatch");}
    return 0;
}
