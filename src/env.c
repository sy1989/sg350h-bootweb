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
/* ---- editable env blocks (SG350H: 512 KiB, CRC over the whole block) ----
 * The 128 KiB path above is the D840N block with its envver marker and the
 * template repair. The SG350H env is a different animal: 0x80000 bytes at
 * 0x180000, CRC over ALL of it, no envver, and the operator only ever wants
 * to change bootcmd (the vendor keeps the MAC and mtdparts there). These
 * helpers therefore never rebuild from a template: they rewrite one value and
 * keep every other variable exactly as it was. */
#define ENV_HEAD 4u
#define ENV_SCAN 0x10000u          /* variables fit in the first 64 KiB */
#define ENV_MAX_VARS 128u
#define ENV_KEY_MAX 31u
#define BW_ENV_VALUE_MAX 1024u
struct env_var { uint32_t at, len; };

/* U-Boot reads this env with nand_read_skip_bad(): bad erase blocks are
 * skipped and the following good blocks are compacted into a contiguous
 * buffer, with the remaining tail padded with zero. Mirror that mapping here.
 *
 * Return 0 when the index-th good block was found, 1 when index is past the
 * last good block, and -1 on a bad-block query failure. */
static int env_good_block(const struct bw_port *p,uint32_t offset,uint32_t size,
                          uint32_t index,uint32_t *phys,char error[BW_ERROR_SIZE]) {
    uint32_t at,seen=0;
    if(!p||!p->read)return bw_fail(error,"env block read needs a port");
    for(at=0;at<size;at+=BW_ERASE_SIZE) {
        int b=0;
        if(p->is_bad) {
            b=p->is_bad(p->context,offset+at);
            if(b<0)return bw_fail(error,"env bad-block query failed");
        }
        if(!b) {
            if(seen==index) {*phys=offset+at;return 0;}
            seen++;
        }
    }
    return 1;
}
/* Read [logical, logical+len) from the compacted 512 KiB image. Logical bytes
 * beyond the last good erase block are zero, exactly as in U-Boot's read
 * buffer. dst may be the caller's scratch buffer. */
static int env_read_logical(const struct bw_port *p,uint32_t offset,uint32_t size,
                            uint32_t logical,uint8_t *dst,size_t len,
                            char error[BW_ERROR_SIZE]) {
    uint32_t pos=logical;
    size_t done=0;
    if(!p||!p->read||!dst)return bw_fail(error,"env block read needs a buffer");
    if((uint64_t)logical+(uint64_t)len>(uint64_t)size)
        return bw_fail(error,"env read exceeds the block");
    while(done<len) {
        uint32_t index=pos/BW_ERASE_SIZE,intra=pos%BW_ERASE_SIZE,phys=0;
        size_t take=BW_ERASE_SIZE-intra;
        int rc=env_good_block(p,offset,size,index,&phys,error);
        if(rc<0)return -1;
        if(rc) {bw_zero(dst+done,len-done);return 0;}
        if(take>len-done)take=len-done;
        if(p->read(p->context,phys+intra,dst+done,take))
            return bw_fail(error,"env block read failed");
        done+=take;pos+=take;
    }
    return 0;
}
/* CRC over the compacted [4,size) image in scratch-sized chunks.
 *
 * The reads must start at the block base: the port rejects an offset that is
 * not BW_PAGE_SIZE aligned (bw_nand_read checks it before touching the chip),
 * so a loop starting at ENV_HEAD turned the very first chunk into a read at
 * offset+4 and every SG350H env check failed with "env block read failed"
 * while the same bytes were perfectly readable through /api/read. Skip the
 * 4-byte length field inside the first chunk instead. */
static int stream_crc(const struct bw_port *p,uint32_t offset,uint32_t size,
                      uint8_t *buf,size_t buf_bytes,uint32_t *stored,
                      uint32_t *calculated,char error[BW_ERROR_SIZE]) {
    uint32_t at=0,c=0xffffffffu;
    if(!p||!p->read||!buf||buf_bytes<64||size<=ENV_HEAD)
        return bw_fail(error,"env block is too small");
    while(at<size) {
        size_t take=size-at;
        if(take>buf_bytes)take=buf_bytes;
        /* Keep every logical offset a multiple of ENV_SCAN so that the chunk
         * base stays page aligned too; only the last chunk may be shorter. */
        if(take>ENV_SCAN)take=ENV_SCAN;
        if(env_read_logical(p,offset,size,at,buf,take,error))return -1;
        if(!at) {*stored=bw_le32(buf);c=bw_crc32_seed(c,buf+ENV_HEAD,take-ENV_HEAD);}
        else c=bw_crc32_seed(c,buf,take);
        at+=(uint32_t)take;
    }
    *calculated=c^0xffffffffu;return 0;
}
/* NUL-separated k=v list starting at byte 4. Returns -1 when a variable runs
 * past the scanned window (a damaged block, never silently accepted). */
static int env_parse(const uint8_t *buf,uint32_t scan,struct env_var *vars,
                     unsigned max,unsigned *count) {
    uint32_t at=ENV_HEAD;unsigned n=0;
    *count=0;
    while(at<scan&&buf[at]) {
        uint32_t end=at;
        while(end<scan&&buf[end])end++;
        if(end==scan)return -1;
        if(n==max)return -1;
        vars[n].at=at;vars[n].len=end-at;n++;
        at=end+1;
    }
    *count=n;return 0;
}
int bw_env_check_block(const struct bw_port *p,uint32_t offset,uint32_t size,
                       void *scratch,size_t scratch_bytes,
                       struct bw_env_status *st,char error[BW_ERROR_SIZE]) {
    uint8_t *buf=scratch;uint32_t stored=0,calc=0,scan,at;
    if(!p||!st||!buf||scratch_bytes<ENV_SCAN)
        return bw_fail(error,"env check needs a 64 KiB buffer");
    bw_zero(st,sizeof(*st));
    if(stream_crc(p,offset,size,buf,ENV_SCAN,&stored,&calc,error))return -1;
    st->crc_stored=stored;st->crc_calc=calc;st->crc_ok=stored==calc;
    st->version_ok=1;              /* this block has no envver */
    st->needs_repair=!st->crc_ok;
    scan=size<ENV_SCAN?size:ENV_SCAN;
    if(env_read_logical(p,offset,size,0,buf,scan,error))return -1;
    /* Scan for ethaddr without a second array: it is the only field the page
     * shows, and a broken terminator must not invalidate the CRC verdict. */
    at=ENV_HEAD;
    while(at<scan&&buf[at]) {
        uint32_t end=at;
        while(end<scan&&buf[end])end++;
        if(end==scan)break;
        if(end-at>8&&buf[at+7]=='='&&bw_equal(buf+at,"ethaddr",7)) {
            size_t copy=end-at-8;if(copy>17)copy=17;
            bw_copy(st->ethaddr,buf+at+8,copy);st->ethaddr[17]=0;break;
        }
        at=end+1;
    }
    return 0;
}
int bw_env_get(const struct bw_port *p,uint32_t offset,uint32_t size,
               const char *key,char *out,size_t out_bytes,
               void *scratch,size_t scratch_bytes,char error[BW_ERROR_SIZE]) {
    uint8_t *buf=scratch;uint32_t scan;struct env_var vars[ENV_MAX_VARS];unsigned n,i;
    size_t klen;
    if(!p||!p->read||!buf||!key||!out||!out_bytes)
        return bw_fail(error,"env read needs a buffer and a key");
    out[0]=0;klen=text_len(key);
    if(!klen||klen>ENV_KEY_MAX)return bw_fail(error,"env key is too long");
    scan=size<ENV_SCAN?size:ENV_SCAN;
    if(scratch_bytes<scan)return bw_fail(error,"env read needs a 64 KiB buffer");
    if(env_read_logical(p,offset,size,0,buf,scan,error))return -1;
    if(env_parse(buf,scan,vars,ENV_MAX_VARS,&n))return bw_fail(error,"env block has no terminator");
    for(i=0;i<n;i++) {
        const char *s=(const char *)buf+vars[i].at;size_t len=vars[i].len;
        if(len>klen&&s[klen]=='='&&bw_equal(s,key,klen)) {
            size_t copy=len-klen-1;
            if(copy>out_bytes-1)copy=out_bytes-1;
            bw_copy(out,s+klen+1,copy);out[copy]=0;
            return 0;
        }
    }
    return 0;                       /* absent: empty value, not an error */
}
/* Rewrite ONE variable, keep the rest verbatim. The MAC, mtdparts and every
 * vendor variable stay as they were; only the value named by key changes
 * (bootcmd in practice). The variable area lives inside ENV_SCAN, which fits
 * in the leading LOGICAL erase block. Like U-Boot, bad physical blocks are
 * skipped: the logical image is the concatenation of the good blocks, with
 * zero padding at the end. Only the first good physical block is erased and
 * written; untouched tail blocks keep their bytes and join the CRC. The
 * whole compacted image is read back and checked.
 * work must hold 2*ENV_SCAN: the original variable area and the rebuilt one. */
int bw_env_set(const struct bw_port *p,uint32_t offset,uint32_t size,
               const char *key,const char *value,void *work,size_t work_bytes,
               char error[BW_ERROR_SIZE]) {
    uint8_t *orig=work,*out=orig+ENV_SCAN;
    uint8_t zero[BW_PAGE_SIZE];
    struct env_var vars[ENV_MAX_VARS];unsigned n,i,matched=0;
    size_t klen,vlen,pos=0,blob;uint32_t stored=0,calc=0,crc_at;
    uint32_t rewrite,at,first=0,good=0;
    if(!p||!p->read||!p->erase||!p->write_page||!orig||!key||!value||
       work_bytes<2*ENV_SCAN||size<BW_ERASE_SIZE||size%BW_ERASE_SIZE||
       offset%BW_ERASE_SIZE)
        return bw_fail(error,"env write needs read/erase/write and a 128 KiB buffer");
    if(!(p->capabilities&BW_CAP_ENV_REPAIR))return bw_fail(error,"env write gate is locked");
    klen=text_len(key);vlen=text_len(value);
    if(!klen||klen>ENV_KEY_MAX)return bw_fail(error,"env key is too long");
    if(vlen>BW_ENV_VALUE_MAX)return bw_fail(error,"env value is longer than 1024 bytes");
    for(i=0;i<klen;i++)
        if(!((key[i]>='a'&&key[i]<='z')||(key[i]>='A'&&key[i]<='Z')||
             (key[i]>='0'&&key[i]<='9')||key[i]=='_'||key[i]=='.'||key[i]=='-'))
            return bw_fail(error,"env key has invalid characters");
    for(i=0;i<vlen;i++)
        if((unsigned char)value[i]<0x20||(unsigned char)value[i]>0x7e)
            return bw_fail(error,"env value must be printable ASCII without line breaks");
    /* Preflight every block before the first erase. Bad blocks are not fatal:
     * U-Boot skips them, so record the first good one and let the later reads
     * walk the same good-block order. A query failure is still fatal. */
    for(at=0;at<size;at+=BW_ERASE_SIZE) {
        int b=0;
        if(p->is_bad) {
            b=p->is_bad(p->context,offset+at);
            if(b<0)return bw_fail(error,"env bad-block query failed");
        }
        if(!b) {if(!good)first=offset+at;good++;}
    }
    if(!good)return bw_fail(error,"env has no good erase block");
    if(stream_crc(p,offset,size,orig,ENV_SCAN,&stored,&calc,error))return -1;
    if(stored!=calc)
        return bw_fail(error,"env CRC is invalid; restore the env block before editing it");
    if(env_read_logical(p,offset,size,0,orig,ENV_SCAN,error))return -1;
    if(env_parse(orig,ENV_SCAN,vars,ENV_MAX_VARS,&n))
        return bw_fail(error,"env block has no terminator");
    /* Rebuild at out+4: replace the matched variable in place, keep order,
     * append when it is absent. The stored CRC covers the zero padding too. */
    blob=ENV_HEAD;
    for(i=0;i<n;i++) {
        const char *s=(const char *)orig+vars[i].at;size_t len=vars[i].len;
        if(len>klen&&s[klen]=='='&&bw_equal(s,key,klen)) {
            if(blob+klen+1+vlen+1>ENV_SCAN)return bw_fail(error,"env variable area exceeds 64 KiB");
            bw_copy(out+blob,key,klen);out[blob+klen]='=';
            bw_copy(out+blob+klen+1,value,vlen);blob+=klen+1+vlen;
            out[blob++]=0;matched=1;
        } else {
            if(len>ENV_SCAN||blob+len+1>ENV_SCAN)return bw_fail(error,"env variable area exceeds 64 KiB");
            bw_copy(out+blob,s,len);blob+=len;out[blob++]=0;
        }
    }
    if(!matched) {
        if(blob+klen+1+vlen+1>ENV_SCAN)return bw_fail(error,"env variable area exceeds 64 KiB");
        bw_copy(out+blob,key,klen);out[blob+klen]='=';
        bw_copy(out+blob+klen+1,value,vlen);blob+=klen+1+vlen;
        out[blob++]=0;
    }
    /* Variables never exceed ENV_SCAN (64 KiB), so they fit in the leading
     * erase block. Round up to whole erase blocks: only that prefix is
     * erased/written, the tail blocks keep their existing bytes. */
    rewrite=(uint32_t)((blob+BW_ERASE_SIZE-1)/BW_ERASE_SIZE)*BW_ERASE_SIZE;
    if(rewrite>size)rewrite=size;
    /* CRC over [4,blob) rebuilt bytes, [blob,rewrite) zeros that will be
     * programmed into the erased prefix, then the COMPACTED logical tail:
     * good physical blocks in order, zeros where a bad block was skipped.
     * orig is reused as a chunk buffer here; it is re-read before the final
     * comparison below. */
    {uint32_t c=0xffffffffu,left;
     c=bw_crc32_seed(c,out+ENV_HEAD,blob-ENV_HEAD);
     bw_zero(zero,sizeof(zero));
     left=rewrite-(uint32_t)blob;
     while(left) {size_t take=left>sizeof(zero)?sizeof(zero):left;
         c=bw_crc32_seed(c,zero,take);left-=take;}
     for(at=rewrite;at<size;) {
         size_t take=size-at;
         if(take>ENV_SCAN)take=ENV_SCAN;
         if(env_read_logical(p,offset,size,at,orig,take,error))return -1;
         c=bw_crc32_seed(c,orig,take);at+=(uint32_t)take;}
     crc_at=c^0xffffffffu;}
    out[0]=(uint8_t)crc_at;out[1]=(uint8_t)(crc_at>>8);
    out[2]=(uint8_t)(crc_at>>16);out[3]=(uint8_t)(crc_at>>24);
    for(at=0;at<rewrite;at+=BW_ERASE_SIZE)
        if(p->erase(p->context,first+at))return bw_fail(error,"env block erase failed");
    bw_zero(zero,sizeof(zero));
    for(pos=0;pos<rewrite;pos+=BW_PAGE_SIZE) {
        const uint8_t *src;
        if(pos+BW_PAGE_SIZE<=blob)src=out+pos;
        else {
            size_t have=blob>pos?blob-pos:0;
            /* Every later page is all-zero; only the one page that straddles
             * the end of the variables carries data. Zero it every time --
             * reusing the previous tail page wrote the block head again. */
            bw_zero(zero,sizeof(zero));
            if(have)bw_copy(zero,out+pos,have);
            src=zero;
        }
        if(p->write_page(p->context,first+(uint32_t)pos,src))
            return bw_fail(error,"env page write failed");
    }
    /* Full compacted-image readback: the CRC and the new value must both be
     * where U-Boot will find them after skipping bad blocks. */
    if(stream_crc(p,offset,size,orig,ENV_SCAN,&stored,&calc,error))return -1;
    if(stored!=calc)return bw_fail(error,"env readback crc mismatch");
    {size_t check=blob<ENV_SCAN?blob:ENV_SCAN;
     if(env_read_logical(p,offset,size,0,orig,check,error))return -1;
     if(!bw_equal(orig,out,check))return bw_fail(error,"env readback differs");}
    return 0;
}
/* Replace the WHOLE environment with text: one `key=value` per line. Unlike
 * bw_env_set this does not preserve anything -- the text is the new env, which
 * is what an operator editing the full listing in the page expects. Every line
 * is validated before the first erase, so a typo cannot leave a half-written
 * block. Layout, CRC coverage, zero padding and the readback check are the
 * same as bw_env_set: only good physical blocks are used and the tail blocks
 * keep their existing bytes. */
int bw_env_replace_block(const struct bw_port *p,uint32_t offset,uint32_t size,
                         const char *text,size_t text_bytes,void *work,
                         size_t work_bytes,char error[BW_ERROR_SIZE]) {
    uint8_t *orig=work,*out=orig+ENV_SCAN;
    uint8_t zero[BW_PAGE_SIZE];
    size_t blob=ENV_HEAD,pos=0,i=0,k;
    uint32_t stored=0,calc=0,crc_at,rewrite,at,first=0,good=0;
    if(!p||!p->read||!p->erase||!p->write_page||!orig||!text||
       work_bytes<2*ENV_SCAN||size<BW_ERASE_SIZE||size%BW_ERASE_SIZE||
       offset%BW_ERASE_SIZE)
        return bw_fail(error,"env write needs read/erase/write and a 128 KiB buffer");
    if(!(p->capabilities&BW_CAP_ENV_REPAIR))return bw_fail(error,"env write gate is locked");
    while(i<text_bytes) {
        size_t start=i,line,klen,vlen,eq=0;
        while(i<text_bytes&&text[i]!='\n')i++;
        line=i-start;
        if(i<text_bytes)i++;                       /* swallow the LF */
        if(line&&text[start+line-1]=='\r')line--;  /* tolerate CRLF pastes */
        if(!line)continue;                         /* blank line */
        while(eq<line&&text[start+eq]!='=')eq++;
        if(!eq||eq>=line)return bw_fail(error,"env line is not key=value");
        klen=eq;vlen=line-eq-1;
        if(klen>ENV_KEY_MAX)return bw_fail(error,"env key is too long");
        if(vlen>BW_ENV_VALUE_MAX)return bw_fail(error,"env value is longer than 1024 bytes");
        for(k=0;k<klen;k++) {
            char c=text[start+k];
            if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
                 c=='_'||c=='.'||c=='-'))
                return bw_fail(error,"env key has invalid characters");
        }
        for(k=0;k<vlen;k++) {
            unsigned char c=(unsigned char)text[start+eq+1+k];
            if(c<0x20||c>0x7e)
                return bw_fail(error,"env value must be printable ASCII without line breaks");
        }
        if(blob+klen+1+vlen+1>ENV_SCAN)
            return bw_fail(error,"env variable area exceeds 64 KiB");
        bw_copy(out+blob,text+start,klen);out[blob+klen]='=';
        bw_copy(out+blob+klen+1,text+start+eq+1,vlen);blob+=klen+1+vlen;
        out[blob++]=0;
    }
    /* Terminator. An empty text is refused above (a 4-byte CRC over nothing is
     * a block U-Boot reads as "no variables" and would silently lose bootcmd). */
    if(blob<=ENV_HEAD)return bw_fail(error,"env text has no variables");
    if(blob+1>ENV_SCAN)return bw_fail(error,"env variable area exceeds 64 KiB");
    out[blob++]=0;
    for(at=0;at<size;at+=BW_ERASE_SIZE) {
        int b=0;
        if(p->is_bad) {
            b=p->is_bad(p->context,offset+at);
            if(b<0)return bw_fail(error,"env bad-block query failed");
        }
        if(!b) {if(!good)first=offset+at;good++;}
    }
    if(!good)return bw_fail(error,"env has no good erase block");
    if(stream_crc(p,offset,size,orig,ENV_SCAN,&stored,&calc,error))return -1;
    if(stored!=calc)
        return bw_fail(error,"env CRC is invalid; restore the env block before editing it");
    rewrite=(uint32_t)((blob+BW_ERASE_SIZE-1)/BW_ERASE_SIZE)*BW_ERASE_SIZE;
    if(rewrite>size)rewrite=size;
    {uint32_t c=0xffffffffu,left;
     c=bw_crc32_seed(c,out+ENV_HEAD,blob-ENV_HEAD);
     bw_zero(zero,sizeof(zero));
     left=rewrite-(uint32_t)blob;
     while(left) {size_t take=left>sizeof(zero)?sizeof(zero):left;
         c=bw_crc32_seed(c,zero,take);left-=take;}
     for(at=rewrite;at<size;) {
         size_t take=size-at;
         if(take>ENV_SCAN)take=ENV_SCAN;
         if(env_read_logical(p,offset,size,at,orig,take,error))return -1;
         c=bw_crc32_seed(c,orig,take);at+=(uint32_t)take;}
     crc_at=c^0xffffffffu;}
    out[0]=(uint8_t)crc_at;out[1]=(uint8_t)(crc_at>>8);
    out[2]=(uint8_t)(crc_at>>16);out[3]=(uint8_t)(crc_at>>24);
    for(at=0;at<rewrite;at+=BW_ERASE_SIZE)
        if(p->erase(p->context,first+at))return bw_fail(error,"env block erase failed");
    for(pos=0;pos<rewrite;pos+=BW_PAGE_SIZE) {
        const uint8_t *src;
        if(pos+BW_PAGE_SIZE<=blob)src=out+pos;
        else {
            size_t have=blob>pos?blob-pos:0;
            bw_zero(zero,sizeof(zero));
            if(have)bw_copy(zero,out+pos,have);
            src=zero;
        }
        if(p->write_page(p->context,first+(uint32_t)pos,src))
            return bw_fail(error,"env page write failed");
    }
    if(stream_crc(p,offset,size,orig,ENV_SCAN,&stored,&calc,error))return -1;
    if(stored!=calc)return bw_fail(error,"env readback crc mismatch");
    {size_t check=blob<ENV_SCAN?blob:ENV_SCAN;
     if(env_read_logical(p,offset,size,0,orig,check,error))return -1;
     if(!bw_equal(orig,out,check))return bw_fail(error,"env readback differs");}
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
