/* SPDX-License-Identifier: GPL-2.0-only
 * Tiny HTTP service; no filesystem, command interpreter, multipart or templates.
 * This is compiled into the unadapted ELF, but cannot run without a verified
 * vendor network/NAND/watchdog/entropy adapter. */
#include "platform.h"
#include "internal.h"
#include "web.inc"
struct server {
    struct bw_platform *p;
    struct bw_task task;
    struct bw_port writer;
    uint64_t next_id;
    const char *phase;
    uint32_t done,total;
    struct bw_env_status env;
    uint32_t env_known;
    uint32_t base_known;
    /* Validated upgrade, executed in the bw_serve() loop after the reply:
     * bw_self_upgrade() reports progress through serve_one(), which must not
     * recurse into an open connection. */
    uint32_t upgrade_pending, upgrade_len, upgrade_target;
    /* One-shot RAM boot: fit = task.buffer + offset, executed after the 202
     * reply so do_bootm (which never returns) is not inside an open socket. */
    uint32_t ram_boot_pending;
    void *ram_fit;
    size_t ram_fit_len;
    /* The single boot window (`bootm 0x93000000` without `serve`): seen means
     * the service has been armed, either by GET /recover or by the Reset hold
     * the platform reports through p->key_entry. Until then only /recover is
     * answered; once armed window_end is cleared and the service stays up.
     * boot_requested is /api/boot handing control back to U-Boot. */
    uint32_t seen, boot_requested;
    /* How this instance was entered, for the serial log and /api/state:
     * 0 = explicit `serve` (no window), 1 = GET /recover, 2 = Reset hold. */
    uint32_t entry_source;
    /* 清空配置: /api/ubi-reset/overlay sets ubi_pending, executed after the
     * reply so progress can be polled. ubi_cleared (PEBs the overlay clear
     * handed back) survives for the page's completion log. */
    uint32_t ubi_pending, ubi_cleared;
    /* bootcmd probe result (SG350H): checked=0 means "not read yet/read
     * failed", so the page shows nothing instead of a false warning. */
    uint32_t bootcmd_checked, bootcmd_has_bootweb;
    /* Why env_known is 0, verbatim from bw_env_check_block(): the page must be
     * able to tell "a page cannot be read" (ECC) from "the bad-block query
     * failed" (-1), because the two need completely different fixes. */
    char env_error[BW_ERROR_SIZE];
    uint64_t window_end;
    /* Hard stop for the rx_alive() slide: window_end is pushed forward while
     * the adapter reports "a frame cannot arrive yet", but never beyond this,
     * so a device with no cable still boots after window_ms + BW_LINK_WAIT_MS
     * instead of waiting for a link that will never come. */
    uint64_t window_cap;
};
struct output {char data[6144];size_t n;int overflow;};
static void append(struct output *o,const char *s) {
    while(*s) {if(o->n+1>=sizeof(o->data)){o->overflow=1;return;}o->data[o->n++]=*s++;}o->data[o->n]=0;
}
static void number(struct output *o,uint64_t n) {
    char tmp[21],one[2]={0,0};unsigned i=0;
    do {tmp[i++]=(char)('0'+n%10);n/=10;}while(n);
    while(i){one[0]=tmp[--i];append(o,one);}
}
/* JSON string body only (no quotes): the serial log contains CR/LF and the
 * odd quote, both of which would otherwise break /api/diag. */
static void append_byte(struct output *o,char c) {
    if(o->n+1>=sizeof(o->data)){o->overflow=1;return;}
    o->data[o->n++]=c;o->data[o->n]=0;
}
static void append_json_text(struct output *o,const char *s) {
    static const char hex[]="0123456789abcdef";
    while(*s) {
        unsigned char c=(unsigned char)*s++;
        if(c=='"'||c=='\\') {append_byte(o,'\\');append_byte(o,(char)c);}
        else if(c=='\n') {append_byte(o,'\\');append_byte(o,'n');}
        else if(c=='\r') {append_byte(o,'\\');append_byte(o,'r');}
        else if(c=='\t') {append_byte(o,'\\');append_byte(o,'t');}
        else if(c<0x20) {append_byte(o,'\\');append_byte(o,'u');append_byte(o,'0');
                         append_byte(o,'0');append_byte(o,hex[c>>4]);append_byte(o,hex[c&15]);}
        else append_byte(o,(char)c);
    }
}
static int transmit(struct server *s,int fd,const void *v,size_t n) {
    const uint8_t *p=v;
    while(n) {int z=s->p->send(s->p->context,fd,p,n);if(z<=0||(size_t)z>n)return -1;p+=z;n-=z;s->p->poll(s->p->context);}return 0;
}
static int reply(struct server *s,int fd,int status,const char *type,const void *data,size_t n) {
    struct output h;bw_zero(&h,sizeof(h));
    append(&h,status==200?"HTTP/1.1 200 OK\r\n":status==202?"HTTP/1.1 202 Accepted\r\n":
           status==403?"HTTP/1.1 403 Forbidden\r\n":
           status==409?"HTTP/1.1 409 Conflict\r\n":"HTTP/1.1 400 Bad Request\r\n");
    append(&h,"Connection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n");
    append(&h,"Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'\r\n");
    append(&h,"Content-Type: ");append(&h,type);append(&h,"\r\nContent-Length: ");number(&h,n);append(&h,"\r\n\r\n");
    if(h.overflow||transmit(s,fd,h.data,h.n))return -1;return transmit(s,fd,data,n);
}
/* /recover only arms the service; the browser is then sent to the real page so
 * the URL, refresh and history all behave like a normal visit. */
static int redirect(struct server *s,int fd,const char *to) {
    struct output h;bw_zero(&h,sizeof(h));
    append(&h,"HTTP/1.1 302 Found\r\nLocation: ");append(&h,to);
    append(&h,"\r\nContent-Length: 0\r\nContent-Type: text/plain\r\nConnection: close\r\n"
              "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n\r\n");
    if(h.overflow)return -1;
    return transmit(s,fd,h.data,h.n);
}
static int enabled(struct server *s) {    uint32_t caps=s->writer.capabilities;
    const struct bw_layout_info *li=bw_layout_info(s->task.layout);
    if(!li||(caps&BW_REQUIRED)!=BW_REQUIRED)return 0;
    if(!(caps&BW_CAP_NATIVE_LAYOUT))return 0;
    {unsigned i;for(i=0;i<s->task.result.count;i++)
        if(s->task.result.writes[i].offset==li->root_offset&&!(caps&BW_CAP_ROOT_WRITE))return 0;}
    return s->task.result.kind!=BW_UBOOT||(caps&(BW_CAP_SERIAL_RESCUE|BW_CAP_BOOT_CONTAINER))==(BW_CAP_SERIAL_RESCUE|BW_CAP_BOOT_CONTAINER);
}
static void env_state(struct server *s,struct output *o) {
    append(o,",\"env\":{\"known\":");append(o,s->env_known?"true":"false");
    append(o,",\"needs_repair\":");append(o,s->env.needs_repair?"true":"false");
    append(o,",\"crc_ok\":");append(o,s->env.crc_ok?"true":"false");
    append(o,",\"version_ok\":");append(o,s->env.version_ok?"true":"false");
    append(o,",\"ethaddr\":\"");append(o,s->env.ethaddr);append(o,"\"}");
    /* Does bootcmd still chain-load this recovery image? Checked once at boot
     * and again after /api/bootcmd and /api/upgrade, never on every poll (each
     * probe is a 64 KiB read). A bootcmd without the 0x4300000/0x93000000 pair
     * means the next power-on boots straight past the page. */
    append(o,",\"bootcmd\":{\"checked\":");append(o,s->bootcmd_checked?"true":"false");
    append(o,",\"has_bootweb\":");append(o,s->bootcmd_has_bootweb?"true":"false");
    append(o,"}");
}
/* One SG350H table as the page needs it: name, placement, whether the whole
 * span is writable, and which erase-block holes are protected (the page greys
 * those partitions out). Shared by /api/state and /api/layouts so both views
 * can never disagree about a partition. */
static void partitions(struct output *o,uint32_t layout) {
    const struct bw_partition *parts;unsigned pc,j;
    parts=bw_partitions(layout,&pc);
    if(!parts) {append(o,"[]");return;}
    append(o,"[");
    for(j=0;j<pc;j++) {
        struct bw_range pr[4];unsigned pn=bw_protected_ranges(layout,pr,4),x,first=1;
        if(j)append(o,",");
        append(o,"{\"name\":\"");append(o,parts[j].name);
        append(o,"\",\"offset\":");number(o,parts[j].offset);
        append(o,",\"size\":");number(o,parts[j].size);
        append(o,",\"raw\":");append(o,(parts[j].flags&BW_PART_RAW_ADDR)?"true":"false");
        append(o,",\"writable\":");
        append(o,bw_span_writable(layout,parts[j].offset,parts[j].size)?"true":"false");
        append(o,",\"protected\":[");
        for(x=0;x<pn;x++) {
            uint32_t a=pr[x].offset,b=a+pr[x].size;
            if(b<=parts[j].offset||a>=parts[j].offset+parts[j].size)continue;
            if(a<parts[j].offset)a=parts[j].offset;
            if(b>parts[j].offset+parts[j].size)b=parts[j].offset+parts[j].size;
            if(!first)append(o,",");
            first=0;
            append(o,"{\"offset\":");number(o,a-parts[j].offset);
            append(o,",\"size\":");number(o,b-a);append(o,"}");
        }
        append(o,"]}");
    }
    append(o,"]");
}
/* Dotted-quad of the address the service binds. */
static char ipv4_address[16];
static const char *ipv4(void) {
    unsigned v[4]={BW_IPV4_A,BW_IPV4_B,BW_IPV4_C,BW_IPV4_D},i,n=0;
    for(i=0;i<4;i++) {
        unsigned p=1000;
        if(i)ipv4_address[n++]='.';
        while(p>1&&v[i]<p)p/=10;
        while(p) {ipv4_address[n++]=(char)('0'+v[i]/p);v[i]%=p;p/=10;}
    }
    ipv4_address[n]=0;return ipv4_address;
}
/* Both SG350H tables, so the page can switch between "原厂 14 分区" and
 * "ZWRT 7 分区" without a second request per poll. Empty on other boards. */
static void layouts(struct server *s,int fd) {
    static struct output o;uint32_t t[2];unsigned n=0,i;
    bw_zero(&o,sizeof(o));
    if(s->task.layout==BW_LAYOUT_SG350H||s->task.layout==BW_LAYOUT_SG350H_STOCK) {
        t[n++]=BW_LAYOUT_SG350H_STOCK;t[n++]=BW_LAYOUT_SG350H;
    }
    append(&o,"{\"running\":\"");
    append(&o,s->task.layout==BW_LAYOUT_SG350H?"zwrt":
             s->task.layout==BW_LAYOUT_SG350H_STOCK?"stock":"");
    append(&o,"\",\"tables\":[");
    for(i=0;i<n;i++) {
        if(i)append(&o,",");
        append(&o,"{\"id\":\"");append(&o,t[i]==BW_LAYOUT_SG350H?"zwrt":"stock");
        append(&o,"\",\"partitions\":");partitions(&o,t[i]);append(&o,"}");
    }
    append(&o,"]}");
    if(o.overflow) {const char msg[]="{\"error\":\"layout buffer limit\"}";reply(s,fd,409,"application/json",msg,sizeof(msg)-1);}
    else reply(s,fd,200,"application/json; charset=utf-8",o.data,o.n);
}
static void state(struct server *s,int fd,int code) {
    static const char *states[]={"idle","receiving","validating","ready","queued","writing","success","failed","cancelled"};
    static const char *layouts[]={"d840n-ubi","f7005","sg350h","sg350h-stock"};
    static const char *entries[]={"serve","recover","reset-key"};
    struct output o;unsigned i;const struct bw_layout_info *li;bw_zero(&o,sizeof(o));
    /* Report the board actually detected at runtime, not the compile-time
     * default: an F7005 build used to claim skyworth_sk-d840n here, which made
     * the page display the wrong model and would reject its own packages. */
    li=bw_layout_info(s->task.layout);
    append(&o,"{\"version\":\"");append(&o,BW_VERSION);
    /* Which trigger started this instance: the page and /api/log both show it,
     * so a boot entered on the button can be told apart from one opened with
     * /recover (or a TTL `serve`) without a serial cable. */
    append(&o,"\",\"entry\":\"");append(&o,entries[s->entry_source<=2u?s->entry_source:0u]);
    append(&o,"\",\"board\":\"");append(&o,li?li->board:BW_BOARD);
    append(&o,"\",\"model\":\"");append(&o,li?li->model:BW_BOARD);
    append(&o,"\",\"mode\":\"native\",\"notice\":\"");
    if(!s->base_known)
        append(&o,"U-Boot 指纹不在已知白名单（N19/N22），继续刷机有风险，请自行判断");
    append(&o,"\",\"fingerprint_known\":");
    append(&o,s->base_known?"true":"false");
    append(&o,",\"base\":\"");append(&o,s->task.base);append(&o,"\",\"layout\":\"");append(&o,layouts[s->task.layout]);
    append(&o,"\",\"token\":\"");append(&o,s->task.token);append(&o,"\",\"state\":\"");append(&o,states[s->task.state]);
    append(&o,"\",\"id\":\"");number(&o,s->task.id);append(&o,"\",\"error\":\"");append(&o,s->task.error);
    /* Address actually bound by this build: the page used to print a
     * hard-coded 192.168.9.x and lied on every other subnet. */
    append(&o,"\",\"device_ip\":\"");append(&o,ipv4());
    append(&o,"\",\"device_port\":");number(&o,BW_PORT);
    append(&o,",\"phase\":\"");append(&o,s->phase);append(&o,"\",\"done\":");number(&o,s->done);append(&o,",\"total\":");number(&o,s->total);
    append(&o,",\"upload_capacity\":");number(&o,(uint32_t)s->p->upload_capacity);
    /* The UBI stream is generated PEB by PEB while writing, so the package is
     * only limited by the upload buffer; the 233 MiB root partition is larger. */
    append(&o,",\"max_squashfs_package\":");number(&o,(uint32_t)s->p->upload_capacity);
    append(&o,",\"can_confirm\":");append(&o,enabled(s)?"true":"false");
    /* Self-upgrade needs a REAL write path (capabilities carry BW_REQUIRED
     * only when the attach published write callbacks) and the SG350H window. */
    append(&o,",\"can_upgrade\":");
    append(&o,(s->task.layout==BW_LAYOUT_SG350H||s->task.layout==BW_LAYOUT_SG350H_STOCK)&&
              (s->writer.capabilities&BW_REQUIRED)==BW_REQUIRED?"true":"false");
    append(&o,",\"can_env\":");
    append(&o,((s->task.layout==BW_LAYOUT_SG350H||s->task.layout==BW_LAYOUT_SG350H_STOCK)&&
               (s->writer.capabilities&(BW_REQUIRED|BW_CAP_ENV_REPAIR))==
                   (BW_REQUIRED|BW_CAP_ENV_REPAIR))?"true":"false");
    /* The whole-flash page only offers the U-Boot checkbox when THIS build
     * lifted the 0x0..0x180000 lock. Default builds stay greyed out; a tick
     * that the device would silently refuse is never offered.
     * uboot_write_mode tells the page how far the lock was lifted: 1 keeps the
     * BTL block 0x0..0x20000 protected (still TTL-recoverable), 2 opens the
     * whole region. */
    append(&o,",\"can_uboot_write\":");
    /* A local keeps BW_UBOOT_WRITE_MODE out of the && operand: with mode 2 the
     * macro is a constant and clang rejects `x && 2` under -Werror. */
    {int unlocked=BW_UBOOT_WRITE_MODE!=0;
     append(&o,((s->task.layout==BW_LAYOUT_SG350H||s->task.layout==BW_LAYOUT_SG350H_STOCK)&&
                unlocked)?"true":"false");}
    append(&o,",\"uboot_write_mode\":");
    number(&o,BW_UBOOT_WRITE_MODE);
    /* The absolute-address whole-flash route needs the same real write gate as
     * a named-partition restore. The page uses it to send a whole dump as a
     * couple of large slices instead of one request per partition. */
    append(&o,",\"can_whole_write\":");
    append(&o,((s->task.layout==BW_LAYOUT_SG350H||s->task.layout==BW_LAYOUT_SG350H_STOCK)&&
               (s->writer.capabilities&BW_REQUIRED)==BW_REQUIRED)?"true":"false");
    /* Write gate for 清空配置 (overlay clear). */
    append(&o,",\"can_ubi\":");
    append(&o,((s->task.layout==BW_LAYOUT_SG350H||
                s->task.layout==BW_LAYOUT_SG350H_STOCK)&&
               (s->writer.capabilities&BW_REQUIRED)==BW_REQUIRED)?"true":"false");
    /* "清空配置" reports how many PEBs the overlay actually used: 0 means the
     * volume was already empty and nothing was erased. */
    append(&o,",\"ubi_cleared\":");number(&o,s->ubi_cleared);
    append(&o,",\"can_reboot\":");append(&o,s->task.state==BW_QUEUED||s->task.state==BW_WRITING||
        !s->p->reboot||(s->p->nand.capabilities&BW_REQUIRED)!=BW_REQUIRED?"false":"true");
    if(s->task.result.count) {
        append(&o,",\"result\":{\"kind\":\"");append(&o,s->task.result.kind==BW_SYSTEM?"system":"uboot");
        append(&o,"\",\"sha256\":\"");append(&o,s->task.result.package_sha256);append(&o,"\",\"writes\":[");
        for(i=0;i<s->task.result.count;i++) {
            const struct bw_span *w=&s->task.result.writes[i];if(i)append(&o,",");
            append(&o,"{\"name\":\"");append(&o,w->name);append(&o,"\",\"offset\":");number(&o,w->offset);
            append(&o,",\"length\":");number(&o,w->length);
            append(&o,",\"capacity\":");number(&o,w->capacity);append(&o,",\"sha256\":\"");append(&o,w->sha256);append(&o,"\"}");
        }
        append(&o,"]}");
        if(s->task.restore) {
            append(&o,",\"restore\":{\"partition\":\"");append(&o,s->task.partition);
            append(&o,"\",\"mode\":\"");
            append(&o,s->task.result.restore_mode==BW_RESTORE_PADBAD?"padbad":
                     s->task.result.restore_mode==BW_RESTORE_SKIPBAD?"skipbad":"oob");
            append(&o,"\",\"skipped\":");number(&o,s->task.result.restore_skipped);
            append(&o,",\"bad\":");number(&o,s->task.result.restore_bad);
            append(&o,",\"truncated\":");number(&o,s->task.result.restore_truncated);
            append(&o,",\"truncated_ff\":");append(&o,s->task.result.restore_truncated_ff?"true":"false");
            append(&o,",\"pad\":");number(&o,s->task.result.restore_pad);
            append(&o,",\"range\":");append(&o,s->task.result.restore_range?"true":"false");
            append(&o,",\"offset\":");number(&o,s->task.result.restore_offset);
            append(&o,"}");
        }
    }
    /* Flash geometry and the partition table: the page slices a whole-flash
     * dump itself (it cannot be uploaded in one piece) and needs to know which
     * byte range belongs to which partition, and which blocks the running
     * image refuses to touch. */
    append(&o,",\"flash_bytes\":");number(&o,BW_FLASH_SIZE);
    append(&o,",\"page_bytes\":");number(&o,BW_PAGE_SIZE);
    /* Spare bytes per page of THIS chip: the page needs it to recognise an OOB
     * dump and to compute the file offset of every slice. */
    append(&o,",\"oob_bytes\":");number(&o,s->writer.oob_bytes);
    append(&o,",\"erase_bytes\":");number(&o,BW_ERASE_SIZE);
    append(&o,",\"partitions\":");partitions(&o,s->task.layout);
    env_state(s,&o);
    append(&o,"}");
    if(o.overflow) {const char msg[]="{\"error\":\"status buffer limit\"}";reply(s,fd,409,"application/json",msg,sizeof(msg)-1);}
    else reply(s,fd,code,"application/json; charset=utf-8",o.data,o.n);
}
/* ---- read-only self test ------------------------------------------------
 * Everything here runs inside the service loop: no erase, no write, no env
 * change, so the page may call it even on a unit whose bootcmd is already
 * broken. level is 2=pass, 1=warn, 0=fail; the page colours rows from this
 * number and never from the prose, so rewording a message cannot turn a
 * failure green. */
static void diag_item(struct output *o,unsigned *count,const char *id,int level,const char *detail) {
    if((*count)++)append(o,",");
    append(o,"{\"id\":\"");append(o,id);append(o,"\",\"level\":");number(o,level);
    append(o,",\"detail\":\"");append(o,detail);append(o,"\"}");
}
/* Tiny string builders for diag details: the page shows the numbers inline, so
 * "3 好 / 0 坏 / 1 查询失败" tells the operator which of the three failures it
 * is without a TTL cable. */
static char *diag_put(char *d,const char *s) {while(*s)*d++=*s++;return d;}
static char *diag_num(char *d,uint32_t v) {
    char t[11];unsigned i=0;
    do {t[i++]=(char)('0'+v%10);v/=10;} while(v);
    while(i)*d++=t[--i];
    return d;
}
/* The bootweb slot this board actually boots from. The SG350H offset is not
 * universal: on a D840N 0x4300000 is rootfs, on an F7005 it is past the secure
 * boot floor, so a self test that hard-coded it would report on flash the page
 * never writes. "window" only exists as a concept on the SG350H layouts (that
 * is the only board with a 4 MiB self-upgrade window). */
/* Every layout in this tree is an SG350H table, so the bootweb slot is the
 * same 4 MiB window in "others" that bootcmd loads. Kept as a function so the
 * self test has one place to change if the window ever moves. */
static uint32_t self_slot(const struct server *s) {
    (void)s;
    return BW_SG350H_BOOTWEB_OFFSET;
}
static void diag_run(struct server *s,int fd) {
    struct output o;uint32_t off;uint64_t t0,t1;const struct bw_partition *ps;unsigned pc,i,items=0;
    bw_zero(&o,sizeof(o));
    t0=s->p->milliseconds?s->p->milliseconds(s->p->context):0;
    append(&o,"{\"items\":[");
    if(!s->p->nand.read||!s->p->nand.is_bad)
        diag_item(&o,&items,"mtd",0,"未发现 mtd 读写入口");
    else if(s->writer.oob_bytes==128)
        diag_item(&o,&items,"mtd",2,"OOB 128 B，SPI-NAND 几何");
    else if(s->writer.oob_bytes==64)
        diag_item(&o,&items,"mtd",2,"OOB 64 B，并行 NAND 几何");
    else
        diag_item(&o,&items,"mtd",1,"OOB 不是 64/128 B");
    ps=bw_partitions(s->task.layout,&pc);
    if(!ps||!pc)diag_item(&o,&items,"layout",0,"分区表为空");
    else {
        int bad=0;
        /* A sub-span is intentional: the SG350H tables list boot 0..0x200000
         * and then env 0x180000..0x200000 inside it. Only a PARTIAL overlap
         * (starts inside the previous span but ends past it) means the two
         * write targets really do collide. */
        for(i=1;i<pc;i++) {
            uint64_t prev_end=(uint64_t)ps[i-1].offset+ps[i-1].size;
            uint64_t end=(uint64_t)ps[i].offset+ps[i].size;
            if(ps[i].offset<prev_end&&end>prev_end)bad=1;
        }
        if((uint64_t)ps[pc-1].offset+ps[pc-1].size>BW_FLASH_SIZE)bad=1;
        diag_item(&o,&items,"layout",bad?0:2,bad?"分区部分重叠或越过 flash 末尾":"分区地址连续，未越过 flash");
    }
    diag_item(&o,&items,"base",s->base_known?2:0,s->base_known?"BTL 指纹在已知白名单":"BTL 指纹不在白名单");
    if(!s->env_known) {
        /* The verbatim error decides the fix: "env block read failed" is a NAND
         * read (ECC) problem, "env bad-block query failed" is is_bad returning
         * -1, which is a query problem, not a bad block. */
        char d[160];char *q=d;
        q=diag_put(q,"env 块读取失败：");
        q=diag_put(q,s->env_error[0]?s->env_error:"(未记录原因)");
        *q=0;
        diag_item(&o,&items,"env",0,d);
    }
    else if(!s->env.crc_ok)diag_item(&o,&items,"env",0,"env CRC 异常");
    else diag_item(&o,&items,"env",2,"env CRC 正常");
    if(!s->bootcmd_checked)diag_item(&o,&items,"bootcmd",1,"尚未探测 bootcmd");
    else diag_item(&o,&items,"bootcmd",s->bootcmd_has_bootweb?2:0,
                   s->bootcmd_has_bootweb?"bootcmd 已加载本页":"bootcmd 缺启动链，重启不会进本页");
    /* The self-upgrade writes 512 KiB from the window start; four good blocks
     * are what it needs, so report the count the executor will re-check. A
     * query that fails (-1) is NOT a bad block: say which one it is, because
     * the two have different fixes. */
    {unsigned good=0,badn=0,err=0;uint32_t slot=self_slot(s);
     if(s->task.layout!=BW_LAYOUT_SG350H&&s->task.layout!=BW_LAYOUT_SG350H_STOCK)
         diag_item(&o,&items,"window",1,"本布局没有 bootweb 自升级窗口（仅 SG350H）");
     else if(!s->p->nand.is_bad)diag_item(&o,&items,"window",0,"没有坏块查询入口，无法确认窗口");
     else {
         for(off=slot;off<slot+BW_ERASE_SIZE*4;off+=BW_ERASE_SIZE) {
             int b=s->p->nand.is_bad(s->p->nand.context,off);
             if(b<0)err++;else if(b)badn++;else good++;
         }
         if(good>=4)diag_item(&o,&items,"window",2,"升级窗口 4 块全好");
         else {
             char d[96];char *q=d;
             q=diag_put(q,"升级窗口 好=");q=diag_num(q,good);
             q=diag_put(q," 坏=");q=diag_num(q,badn);
             q=diag_put(q," 查询失败=");q=diag_num(q,err);
             *q=0;
             diag_item(&o,&items,"window",0,d);
         }
     }
    }
    t1=s->p->milliseconds?s->p->milliseconds(s->p->context):0;
    diag_item(&o,&items,"clock",(t1&&t1>=t0)?2:0,(t1&&t1>=t0)?"计时器单调":"计时器异常");
    /* Same 32 bytes twice: catches a driver that returns stale or shifted data
     * without touching the protected fingerprint region. */
    {uint8_t first[32],*sc=(uint8_t *)s->p->scratch;int bad=0;
     if(!sc||!s->p->nand.read)bad=1;
     else if(s->p->nand.read(s->p->nand.context,BW_SG350H_BOOTWEB_OFFSET,sc,32))bad=1;
     else {
         for(i=0;i<32;i++)first[i]=sc[i];
         if(s->p->nand.read(s->p->nand.context,BW_SG350H_BOOTWEB_OFFSET,sc,32))bad=1;
         else for(i=0;i<32;i++)if(first[i]!=sc[i])bad=1;
     }
     diag_item(&o,&items,"read",bad?0:2,
               (!sc||!s->p->nand.read)?"缺少 scratch 缓冲或读入口":(bad?"同一块两次读取不一致":"同一块两次读取一致"));}
#if defined(__aarch64__)
    {extern char __bss_end[];uintptr_t sp;__asm__ volatile("mov %0, sp":"=r"(sp));
     diag_item(&o,&items,"stack",(sp>(uintptr_t)__bss_end+0x2000)?2:0,
               (sp>(uintptr_t)__bss_end+0x2000)?"栈与 bss 不重叠":"栈余量不足");}
#else
    diag_item(&o,&items,"stack",1,"仅真机检查");
#endif
    {uintptr_t end=(uintptr_t)s->p->upload+(uintptr_t)s->p->upload_capacity;
     diag_item(&o,&items,"buffer",end<=0xa0000000u?2:0,end<=0xa0000000u?"上传缓冲在 DRAM 内":"上传缓冲越界");}
    append(&o,"],\"ms\":");number(&o,(uint32_t)(t1-t0));
    /* Boot-time serial log (gd/relocaddr/bad-block lines), read-only. The
     * platform owns the buffer; the service only copies it into the reply. */
    if(s->p->serial_log) {
        char log[3200];size_t n=s->p->serial_log(log,sizeof(log));
        append(&o,",\"serial\":\"");append_json_text(&o,log);append(&o,"\"");
        (void)n;
    }
    append(&o,"}");
    reply(s,fd,200,"application/json; charset=utf-8",o.data,o.n);
}
/* ---- Reset key -----------------------------------------------------------
 * ZWRT source agrees with this image on all four numbers:
 *   zx279133-star-sg350h.dts  button-reset gpios = <&gpio0 0 ACTIVE_LOW>
 *   zx279133.dtsi             gpio0 gpio-ranges = <&pinctrl 0 14 1>
 *   pinctrl driver            bank0 range "count 3 width 2" puts pin12/13/14
 *                             at shift 25/27/29, so pin14 = 0x10e20000[30:29];
 *                             gpio_mux_ranges entry {14,1,1} => GPIO is 1
 *   gpio driver               DIR at +0x00 (1=output), DATA at +0x14, bit =
 *                             line, readw
 * The vendor U-Boot leaves pin14 at function 0, so a plain read always shows
 * "not GPIO". The boot gate therefore claims the 2-bit mux field, samples and
 * restores; this route does exactly the same thing on request, so the page can
 * show a real reading instead of a permanent "invalid".
 * Only the mux field is written and it is restored immediately; DIR and the
 * output registers are never touched, and a mux write that does not read back
 * is reported rather than trusted. Reading an aperture this U-Boot may not have
 * mapped would fault and kill the service, so this stays a route the operator
 * asks for; the auto-run self test never calls it. */
static void key_read(struct server *s,int fd) {
#if defined(__aarch64__)
    struct output o;uint32_t mux,orig;unsigned field,dir,raw,claimed=0,ok=0;
    const char *detail;
    bw_zero(&o,sizeof(o));
    orig=*(volatile uint32_t *)0x10e20000u;
    mux=orig;field=(mux>>29)&3u;
    if(field!=1u) {
        /* Same read-modify-write as bw_reset_gate(): claim, verify, sample,
         * restore. A field that does not read back leaves the reading invalid
         * instead of silently trusting a value we did not write. */
        *(volatile uint32_t *)0x10e20000u=(mux&~0x60000000u)|0x20000000u;
        claimed=1;
        mux=*(volatile uint32_t *)0x10e20000u;
        field=(mux>>29)&3u;
        ok=(field==1u);
    } else ok=1u;
    dir=(unsigned)(*(volatile uint16_t *)0x10d10000u&1u);
    raw=(unsigned)(*(volatile uint16_t *)0x10d10014u&1u);
    if(claimed)*(volatile uint32_t *)0x10e20000u=orig;   /* always restore */
    if(!ok)detail="pin14 mux 写入未生效（读回仍不是 01），读数无效";
    else if(dir)detail="pin14 是输出方向，读数无效";
    else if(!raw)detail="Reset 键按下（line0 低）";
    else if(claimed)detail="Reset 键松开（line0 高，mux 临时切换后已还原）";
    else detail="Reset 键松开（line0 高）";
    append(&o,"{\"mux\":");number(&o,field);
    append(&o,",\"mux_orig\":");number(&o,(orig>>29)&3u);
    append(&o,",\"claimed\":");number(&o,ok?1u:0u);
    append(&o,",\"dir\":\"");append(&o,dir?"out":"in");append(&o,"\"");
    append(&o,",\"raw\":");number(&o,raw);
    append(&o,",\"valid\":");number(&o,(ok&&!dir)?1u:0u);
    append(&o,",\"pressed\":");number(&o,(ok&&!dir&&!raw)?1u:0u);
    append(&o,",\"detail\":\"");append(&o,detail);append(&o,"\"}");
    reply(s,fd,200,"application/json; charset=utf-8",o.data,o.n);
#else
    static const char msg[]=
        "{\"mux\":0,\"dir\":\"in\",\"raw\":0,\"valid\":0,\"pressed\":0,"
        "\"detail\":\"仅真机检查：宿主编译不读物理寄存器\"}";
    (void)s;
    reply(s,fd,200,"application/json; charset=utf-8",msg,sizeof(msg)-1);
#endif
}
static void reject(struct server *s,int fd,const char *msg) {
    struct output o;bw_zero(&o,sizeof(o));append(&o,"{\"error\":\"");append(&o,msg);append(&o,"\"}");reply(s,fd,409,"application/json",o.data,o.n);
}
/* ---- read-only flash probes (page) ---------------------------------------
 * The page must never get a generic command interface: tests/test_bootweb.py
 * pins that ("/api/cmd" and friends must not appear in the page), because a
 * browser that can run arbitrary device commands is an attack surface nobody
 * asked for. But the two questions an operator would otherwise answer over a
 * TTL cable are fixed, and both can be answered safely:
 *
 *   GET /api/scan/<addr>[/<blocks>]   is_bad() for each 128 KiB block
 *   GET /api/read/<addr>[/<len>]      one read() per 128 KiB chunk
 *
 * Both are strictly read-only -- no erase, no page write, no env change, no
 * token -- and they go through the same mtd callbacks the writer uses, so what
 * they report is exactly what a write would hit. */
static int probe_u32(const char *s,uint32_t *out) {
    uint64_t v=0;unsigned q=0,hex=0,any=0;
    if(!s||!out||!s[0])return -1;
    if(s[0]=='0'&&(s[1]=='x'||s[1]=='X')) {hex=1;q=2;}
    for(;s[q];q++) {
        unsigned d;
        if(s[q]>='0'&&s[q]<='9')d=(unsigned)(s[q]-'0');
        else if(hex&&s[q]>='a'&&s[q]<='f')d=(unsigned)(s[q]-'a'+10);
        else if(hex&&s[q]>='A'&&s[q]<='F')d=(unsigned)(s[q]-'A'+10);
        else return -1;
        v=v*(hex?16u:10u)+d;any=1;
        if(v>0xffffffffu)return -1;
    }
    if(!any)return -1;
    *out=(uint32_t)v;return 0;
}
/* "0x4300000/8" -> "0x4300000" + "8" (the second half may be absent). */
static void probe_split(const char *rest,char *first,size_t cap1,char *second,size_t cap2) {
    size_t i=0,j=0;
    while(rest[i]&&rest[i]!='/'&&i+1<cap1) {first[i]=rest[i];i++;}
    first[i]=0;
    if(rest[i]=='/') {
        i++;
        while(rest[i]&&j+1<cap2) {second[j]=rest[i];i++;j++;}
    }
    second[j]=0;
}
static void probe_byte_hex(struct output *o,uint8_t v) {
    static const char hex[]="0123456789abcdef";char one[2]={0,0};
    one[0]=hex[v>>4];append(o,one);one[0]=hex[v&15u];append(o,one);
}
static void scan_route(struct server *s,int fd,const char *rest) {
    struct output o;char a[16],b[16];uint32_t off=0,count=32,i,good=0,badn=0,err=0;
    bw_zero(&o,sizeof(o));
    probe_split(rest,a,sizeof(a),b,sizeof(b));
    if(probe_u32(a,&off)) {reject(s,fd,"scan needs an address: /api/scan/0x4300000/8");return;}
    if(b[0]&&(probe_u32(b,&count)||!count||count>64)) {reject(s,fd,"block count must be 1..64");return;}
    if(!s->p->nand.is_bad) {reject(s,fd,"no bad-block query on this platform");return;}
    if((off&(BW_ERASE_SIZE-1u))||(uint64_t)off+(uint64_t)count*BW_ERASE_SIZE>BW_FLASH_SIZE) {
        reject(s,fd,"address must be 128 KiB aligned and inside flash");return;}
    append(&o,"{\"off\":");number(&o,off);
    append(&o,",\"count\":");number(&o,count);append(&o,",\"blocks\":[");
    for(i=0;i<count;i++) {
        uint32_t at=off+i*BW_ERASE_SIZE;
        int rc=s->p->nand.is_bad(s->p->nand.context,at);
        if(rc<0)err++;else if(rc)badn++;else good++;
        if(i)append(&o,",");
        append(&o,"{\"n\":");number(&o,at/BW_ERASE_SIZE);
        append(&o,",\"off\":");number(&o,at);
        append(&o,",\"rc\":");if(rc<0)append(&o,"-1");else number(&o,(uint64_t)rc);
        append(&o,"}");
        s->p->poll(s->p->context);
    }
    append(&o,"],\"good\":");number(&o,good);
    append(&o,",\"bad\":");number(&o,badn);
    append(&o,",\"err\":");number(&o,err);append(&o,"}");
    reply(s,fd,200,"application/json; charset=utf-8",o.data,o.n);
}
static void read_route(struct server *s,int fd,const char *rest) {
    struct output o;char a[16],b[16];uint32_t off=0,len=BW_ERASE_SIZE,at,ok=0,fail=0;
    bw_zero(&o,sizeof(o));
    probe_split(rest,a,sizeof(a),b,sizeof(b));
    if(probe_u32(a,&off)) {reject(s,fd,"read needs an address: /api/read/0x180000/0x80000");return;}
    if(b[0]&&(probe_u32(b,&len)||!len||len>0x100000u)) {reject(s,fd,"length must be 1..0x100000");return;}
    if(!s->p->scratch||s->p->scratch_capacity<BW_ERASE_SIZE) {reject(s,fd,"no 128 KiB scratch buffer");return;}
    if((off&(BW_PAGE_SIZE-1u))||(uint64_t)off+len>BW_FLASH_SIZE) {
        reject(s,fd,"address must be page aligned and inside flash");return;}
    append(&o,"{\"off\":");number(&o,off);
    append(&o,",\"len\":");number(&o,len);append(&o,",\"chunks\":[");
    for(at=off;at<off+len;at+=BW_ERASE_SIZE) {
        uint32_t take=len-(at-off);uint8_t *buf=(uint8_t *)s->p->scratch;uint32_t i,nonff=0;
        int rc;
        if(take>BW_ERASE_SIZE)take=BW_ERASE_SIZE;
        rc=s->p->nand.read(s->p->nand.context,at,buf,take);
        if(rc)fail++;else ok++;
        if(at!=off)append(&o,",");
        append(&o,"{\"off\":");number(&o,at);
        append(&o,",\"len\":");number(&o,take);
        append(&o,",\"rc\":");number(&o,(uint64_t)(uint32_t)(rc<0?-1:rc));
        append(&o,",\"head\":\"");
        if(!rc)for(i=0;i<8&&i<take;i++)probe_byte_hex(&o,buf[i]);
        append(&o,"\"");
        if(!rc) {
            for(i=0;i<take;i++)if(buf[i]!=0xffu)nonff++;
            append(&o,",\"nonff\":");number(&o,nonff);
        }
        append(&o,"}");
        s->p->poll(s->p->context);
    }
    append(&o,"],\"ok\":");number(&o,ok);
    append(&o,",\"fail\":");number(&o,fail);append(&o,"}");
    reply(s,fd,200,"application/json; charset=utf-8",o.data,o.n);
}
/* GET /api/dump/<addr>/<len> -- raw flash bytes, Content-Type
 * application/octet-stream, len<=0x8000, page aligned. The summary /api/read
 * returns is not enough for forensics: when a flashed image refuses to
 * attach, the interesting bytes (volume table, VID headers) live at fixed
 * offsets and an operator without TTL can pull them over HTTP and audit them
 * on the host. Read failure answers 502; no token, same mtd entry as the
 * writer. */
static void dump_route(struct server *s,int fd,const char *rest) {
    char a[16],b[16];uint32_t off=0,len=0;uint8_t *buf;
    probe_split(rest,a,sizeof(a),b,sizeof(b));
    if(probe_u32(a,&off)) {reject(s,fd,"dump needs an address: /api/dump/0x200000/0x1000");return;}
    if(!b[0]||probe_u32(b,&len)||!len||len>0x8000u)
        {reject(s,fd,"length must be 1..0x8000");return;}
    if(!s->p->nand.read||!s->p->scratch||s->p->scratch_capacity<len)
        {reject(s,fd,"no flash read entry or scratch buffer");return;}
    if((off&(BW_PAGE_SIZE-1u))||(uint64_t)off+(uint64_t)len>BW_FLASH_SIZE)
        {reject(s,fd,"address must be page aligned and inside flash");return;}
    buf=(uint8_t *)s->p->scratch;
    if(s->p->nand.read(s->p->nand.context,off,buf,len))
        {reject(s,fd,"flash read failed");return;}
    reply(s,fd,200,"application/octet-stream",buf,len);
}
/* GET /api/audit -- run the kernel-equivalent structural audit of ubi0
 * (bw_sg350h_audit) and render it. Never writes, never erases. */
static void audit_route(struct server *s,int fd) {
    struct output o;struct bw_ubi_audit a;char error[BW_ERROR_SIZE];
    bw_zero(&o,sizeof(o));
    if(!s->p->nand.read||!s->p->nand.is_bad)
        {reject(s,fd,"audit needs a flash read entry on this platform");return;}
    if(!s->p->scratch||s->p->scratch_capacity<BW_ERASE_SIZE)
        {reject(s,fd,"no 128 KiB scratch buffer");return;}
    if(bw_sg350h_audit(&s->p->nand,s->p->scratch,s->p->scratch_capacity,&a,error))
        {reject(s,fd,error);return;}
    append(&o,"{\"good_pebs\":");number(&o,a.good_pebs);
    append(&o,",\"layouts\":");number(&o,(uint64_t)a.layouts);
    append(&o,",\"seq_match\":");append(&o,a.seq_match?"true":"false");
    append(&o,",\"image_seq\":");number(&o,a.image_seq);
    append(&o,",\"vtbl\":{\"ok\":");append(&o,a.vtbl_ok?"true":"false");
    append(&o,",\"rootfs\":{\"reserved\":");number(&o,a.rootfs_pebs);
    append(&o,",\"static\":");append(&o,a.rootfs_static?"true":"false");
    append(&o,"},\"rootfs_data\":{\"reserved\":");number(&o,a.data_pebs);
    append(&o,",\"dynamic\":");append(&o,a.data_dynamic?"true":"false");
    append(&o,"}}");
    append(&o,",\"pebs\":{\"layout\":");number(&o,a.layout_pebs);
    append(&o,",\"rootfs\":");number(&o,a.rootfs_found);
    append(&o,",\"overlay\":");number(&o,a.overlay_found);
    append(&o,",\"free\":");number(&o,a.free_pebs);
    append(&o,",\"no_ec\":");number(&o,a.no_ec);
    append(&o,",\"ec_bad\":");number(&o,a.ec_bad);
    append(&o,",\"seq_bad\":");number(&o,a.seq_bad);
    append(&o,",\"vid_bad\":");number(&o,a.vid_bad);
    append(&o,",\"alien\":");number(&o,a.alien);
    append(&o,",\"unread\":");number(&o,a.unread);
    append(&o,"},\"rootfs\":{\"dups\":");number(&o,a.rootfs_dups);
    append(&o,",\"stale\":");number(&o,a.rootfs_stale);
    append(&o,",\"holes\":");number(&o,a.rootfs_holes);
    append(&o,",\"badsize\":");number(&o,a.rootfs_badsize);
    append(&o,",\"highest_lnum\":");number(&o,a.rootfs_highest);
    append(&o,",\"used_ebs_min\":");number(&o,a.used_ebs_min);
    append(&o,",\"used_ebs_max\":");number(&o,a.used_ebs_max);
    append(&o,"},\"attach\":");append(&o,a.why?"\"fail\"":"\"ok\"");
    append(&o,",\"why\":\"");
    if(a.why)append_json_text(&o,a.why);
    append(&o,"\"}");
    reply(s,fd,200,"application/json; charset=utf-8",o.data,o.n);
}
/* ---- whole-env access ---------------------------------------------------
 * The page's old "read env" only fed the bootcmd editor, so an operator who
 * wanted to see or keep the environment had nothing to click. Both routes
 * below serve the entire 512 KiB block through the same nand callbacks the
 * writer uses; neither erases nor writes, and neither needs a token.
 *
 *   GET /api/env/text     every variable, one per line, CRC header skipped
 *   GET /api/env/export   the raw block as a .bin download
 *
 * The block is 512 KiB and the only large buffer is the 128 KiB scratch, so
 * both stream block by block instead of building a 512 KiB response. */
static void env_text(struct server *s,int fd) {
    uint8_t *buf;struct output h;
    uint32_t at,end=BW_ENV_SG350H_OFFSET;int prev=0,stopped=0;
    if(!s->p->nand.read||!s->p->scratch||s->p->scratch_capacity<BW_ERASE_SIZE) {
        reject(s,fd,"no flash read or 128 KiB scratch buffer");return;
    }
    buf=(uint8_t *)s->p->scratch;
    /* Pass 1: where does the env image end? A zero entry terminates it, and
     * the first unreadable block terminates it too -- there is nothing honest
     * to print past that point. Knowing the end up front keeps the response a
     * plain Content-Length body, with no chunked framing to get wrong. */
    for(at=BW_ENV_SG350H_OFFSET;at<BW_ENV_SG350H_OFFSET+BW_ENV_SG350H_SIZE;at+=BW_ERASE_SIZE) {
        uint32_t i;
        if(s->p->nand.read(s->p->nand.context,at,buf,BW_ERASE_SIZE))break;
        /* Skip the 4-byte CRC header; its bytes may be zero and would otherwise
         * look like a terminator before the first variable. */
        for(i=(at==BW_ENV_SG350H_OFFSET)?4u:0u;i<BW_ERASE_SIZE;i++) {
            int nul=(buf[i]==0);
            if(nul&&prev) {end=at+i+1;stopped=1;break;}
            prev=nul;
        }
        if(stopped)break;
        end=at+BW_ERASE_SIZE;
        s->p->poll(s->p->context);
    }
    if(end<=BW_ENV_SG350H_OFFSET) {reject(s,fd,"env block read failed");return;}
    bw_zero(&h,sizeof(h));
    append(&h,"HTTP/1.1 200 OK\r\nConnection: close\r\nCache-Control: no-store\r\n"
              "X-Content-Type-Options: nosniff\r\n"
              "Content-Type: text/plain; charset=utf-8\r\nContent-Length: ");
    /* The body starts after the 4-byte CRC header, exactly like the scan
     * above: serving the raw CRC bytes would show up as four garbage
     * characters in front of the first variable. */
    number(&h,end-BW_ENV_SG350H_OFFSET-4);append(&h,"\r\n\r\n");
    if(h.overflow||transmit(s,fd,h.data,h.n))return;
    /* Pass 2: send it. The separator is already NUL, and every NUL becomes a
     * newline in place, so the byte count is identical to pass 1. */
    for(at=BW_ENV_SG350H_OFFSET;at<end;at+=BW_ERASE_SIZE) {
        uint32_t i,skip=(at==BW_ENV_SG350H_OFFSET)?4u:0u,n=BW_ERASE_SIZE;
        if(end-at<n)n=end-at;
        if(s->p->nand.read(s->p->nand.context,at,buf,n))return;
        for(i=skip;i<n;i++)if(!buf[i])buf[i]='\n';
        if(transmit(s,fd,buf+skip,n-skip))return;
        s->p->poll(s->p->context);
    }
}
static void env_export(struct server *s,int fd) {
    uint8_t *buf;struct output h;
    uint32_t at,good=0,bad=0;
    if(!s->p->nand.read||!s->p->scratch||s->p->scratch_capacity<BW_ERASE_SIZE) {
        reject(s,fd,"no flash read or 128 KiB scratch buffer");return;
    }
    buf=(uint8_t *)s->p->scratch;
    /* Pass 1 only counts, because the count belongs in the response header and
     * a header cannot be revised once the body has started. */
    for(at=BW_ENV_SG350H_OFFSET;at<BW_ENV_SG350H_OFFSET+BW_ENV_SG350H_SIZE;at+=BW_ERASE_SIZE) {
        if(s->p->nand.read(s->p->nand.context,at,buf,BW_ERASE_SIZE))bad++;else good++;
        s->p->poll(s->p->context);
    }
    bw_zero(&h,sizeof(h));
    append(&h,"HTTP/1.1 200 OK\r\nConnection: close\r\nCache-Control: no-store\r\n"
              "X-Content-Type-Options: nosniff\r\n"
              "Content-Type: application/octet-stream\r\n"
              "Content-Disposition: attachment; filename=\"env-0x180000-512K.bin\"\r\n");
    append(&h,"X-Bootweb-Env-Good-Chunks: ");number(&h,good);
    append(&h,"\r\nX-Bootweb-Env-Bad-Chunks: ");number(&h,bad);
    append(&h,"\r\nContent-Length: ");number(&h,BW_ENV_SG350H_SIZE);append(&h,"\r\n\r\n");
    if(h.overflow||transmit(s,fd,h.data,h.n))return;
    /* An unreadable block is padded with 0xFF and counted above: a short file
     * would look complete and be trusted, a documented hole will not. */
    for(at=BW_ENV_SG350H_OFFSET;at<BW_ENV_SG350H_OFFSET+BW_ENV_SG350H_SIZE;at+=BW_ERASE_SIZE) {
        uint32_t i;
        if(s->p->nand.read(s->p->nand.context,at,buf,BW_ERASE_SIZE)) {
            for(i=0;i<BW_ERASE_SIZE;i++)buf[i]=0xffu;
        }
        if(transmit(s,fd,buf,BW_ERASE_SIZE))return;
        s->p->poll(s->p->context);
    }
}
/* GET /api/log: the serial ring as plain text, so the page can show what the
 * device is printing without a TTL cable. Read-only, no token. */
static void log_tail(struct server *s,int fd) {
    char buf[3200];
    if(!s->p->serial_log) {
        static const char msg[]="(this build captures no serial output)\n";
        reply(s,fd,200,"text/plain; charset=utf-8",msg,sizeof(msg)-1);return;
    }
    {size_t n=s->p->serial_log(buf,sizeof(buf));reply(s,fd,200,"text/plain; charset=utf-8",buf,n);}
}
/* JSON string: bootcmd is operator text and may contain quotes/backslashes
 * (e.g. setenv bootargs "..."), so it must never be concatenated raw. */
static void json_text(struct output *o,const char *s) {
    append(o,"\"");
    for(;*s;s++) {
        char one[2]={0,0};
        if(*s=='"'||*s=='\\') {append(o,"\\");one[0]=*s;append(o,one);}
        else if((unsigned char)*s>=0x20&&(unsigned char)*s<0x7f) {one[0]=*s;append(o,one);}
    }
    append(o,"\"");
}
static int text_has(const char *hay,const char *needle) {
    size_t n=0,i;
    while(needle[n])n++;
    if(!n)return 1;
    for(;*hay;hay++) {
        for(i=0;i<n&&hay[i];i++) if(hay[i]!=needle[i]) break;
        if(i==n)return 1;
    }
    return 0;
}
/* "Does bootcmd still reach this image?" Both halves matter: the read address
 * (0x4300000, the bootweb slot) and the entry (0x93000000). A vendor bootcmd
 * such as "zxboot" has neither, which is exactly where a fresh install starts:
 * bootweb runs once, and the next power-on boots the system and never comes
 * back. Read-only and cheap (64 KiB), so it runs at boot and after every
 * bootcmd write and self-upgrade -- not on every /api/state poll. */
static void bootcmd_probe(struct server *s) {
    char value[BW_ENV_VALUE_MAX+1],e[BW_ERROR_SIZE];
    s->bootcmd_checked=0;s->bootcmd_has_bootweb=0;
    if(s->task.layout!=BW_LAYOUT_SG350H&&s->task.layout!=BW_LAYOUT_SG350H_STOCK)return;
    e[0]=0;
    if(bw_env_get(&s->writer,BW_ENV_SG350H_BLOCK_OFFSET,BW_ENV_SG350H_BLOCK_SIZE,
                  "bootcmd",value,sizeof(value),s->p->scratch,
                  s->p->scratch_capacity,e))
        return;                          /* unreadable: report "unknown", not a warning */
    s->bootcmd_checked=1;
    /* Any offset in the bootweb window counts here: the page parses the offset
     * and decides whether the chain points at the copy it is about to write.
     * The device only answers "is there a chain at all", so a custom target
     * does not look like a missing chain. */
    s->bootcmd_has_bootweb=text_has(value,"nand read 0x93000000")&&text_has(value,"bootm 0x93000000");
}
/* Read the current bootcmd for the editor. check_block streams the CRC over
 * the whole 512 KiB block, get reads only the variable area, so neither needs
 * a 512 KiB buffer. */
static void bootcmd_get(struct server *s,int fd) {
    struct output o;struct bw_env_status st;char value[BW_ENV_VALUE_MAX+1],e[BW_ERROR_SIZE];
    if(s->task.layout!=BW_LAYOUT_SG350H&&s->task.layout!=BW_LAYOUT_SG350H_STOCK) {
        reject(s,fd,"bootcmd editing requires the SG350H layout");return;}
    e[0]=0;
    if(bw_env_check_block(&s->writer,BW_ENV_SG350H_BLOCK_OFFSET,
                          BW_ENV_SG350H_BLOCK_SIZE,s->p->scratch,
                          s->p->scratch_capacity,&st,e)||
       bw_env_get(&s->writer,BW_ENV_SG350H_BLOCK_OFFSET,
                  BW_ENV_SG350H_BLOCK_SIZE,"bootcmd",value,sizeof(value),
                  s->p->scratch,s->p->scratch_capacity,e)) {
        reject(s,fd,e);return;
    }
    bw_zero(&o,sizeof(o));
    append(&o,"{\"bootcmd\":");json_text(&o,value);
    append(&o,",\"crc_ok\":");append(&o,st.crc_ok?"true":"false");
    append(&o,",\"offset\":");number(&o,BW_ENV_SG350H_BLOCK_OFFSET);
    append(&o,",\"size\":");number(&o,BW_ENV_SG350H_BLOCK_SIZE);
    append(&o,"}");
    reply(s,fd,200,"application/json; charset=utf-8",o.data,o.n);
}
/* A compacted (skipbad) image assumes the partition still has the good blocks
 * it had when the dump was taken. Count the bad blocks it has NOW, before the
 * write, so the page can warn when image + bad blocks exceed the partition and
 * the restore would stop at the partition end. The executor re-checks. */
static void count_restore_bad(struct server *s) {
    const struct bw_partition *parts;unsigned n,i;uint32_t off,bad=0;
    if(!s->p->nand.is_bad)return;
    parts=bw_partitions(s->task.restore_layout?s->task.restore_layout:s->task.layout,&n);
    if(!parts)return;
    for(i=0;i<n;i++)if(bw_string(parts[i].name,s->task.partition)) {
        for(off=parts[i].offset;off<parts[i].offset+parts[i].size;off+=BW_ERASE_SIZE) {
            int b;s->p->poll(s->p->context);
            b=s->p->nand.is_bad(s->p->nand.context,off);
            if(b<0)return; /* leave 0: the executor aborts on its own query */
            if(b)bad++;
        }
        s->task.result.restore_bad=bad;return;
    }
}
/* Body receive loop shared by every upload route. The task MUST already be
 * IDLE with expected length unset: bw_task_begin() arms it.
 * Returns 0 on success, 1 when bw_task_begin rejected the task (the caller
 * must reply with task.error), -1 on a dead connection/deadline (no reply). */
static int receive_task(struct server *s,int fd,uint64_t length) {
    uint64_t deadline=s->p->milliseconds(s->p->context)+300000u;
    if(bw_task_begin(&s->task,(size_t)length,++s->next_id))return 1;
    while(s->task.received<s->task.expected) {
        size_t want=s->task.expected-s->task.received;int z;
        if(s->p->milliseconds(s->p->context)>=deadline) {bw_task_finish(&s->task);return -1;}
        if(want>65536)want=65536;
        z=s->p->recv(s->p->context,fd,s->task.buffer+s->task.received,want,30000);
        if(z<=0||(size_t)z>want) {bw_task_finish(&s->task);return -1;}
        bw_task_feed(&s->task,s->task.buffer+s->task.received,(size_t)z);s->p->poll(s->p->context);
    }
    bw_task_finish(&s->task);return 0;
}
static int prefix(const char *path,const char *pre) {
    size_t i;for(i=0;pre[i];i++)if(path[i]!=pre[i])return 0;return 1;
}
/* READY means the upload passed validation but nothing was written. It must
 * not hold the single upload buffer hostage when the operator walks away
 * without pressing confirm: a later, valid write request simply discards it.
 * Receiving/queued/writing jobs are never discarded -- those are in flight. */
static void discard_unconfirmed(struct server *s) {
    if(s->task.state!=BW_READY)return;
    if(bw_task_cancel(&s->task,s->task.token))return;
    if(s->p->log)s->p->log("[bootweb] discarded unconfirmed task\r\n");
}
static void serve_one(struct server *s,int fast) {
    char header[4096],error[BW_ERROR_SIZE],body[96];struct bw_request r;size_t n=0;int fd=s->p->accept(s->p->context);
    uint64_t deadline=s->p->milliseconds(s->p->context)+(fast?100u:5000u);
    if(fd<=0)return;
    while(n<sizeof(header)) {
        if(s->p->milliseconds(s->p->context)>=deadline)goto close;
        if(s->p->recv(s->p->context,fd,header+n,1,fast?50:5000)!=1)goto close;
        n++;s->p->poll(s->p->context);if(n>=4&&bw_equal(header+n-4,"\r\n\r\n",4))break;
    }
    if(bw_http_parse(header,n,&r,error)) {reject(s,fd,error);goto close;}
    /* ONE boot window, two triggers. Until the service is armed only the
     * explicit /recover page arms it; every other request (including "/" and
     * /api/state) gets a one-line refusal and does NOT extend or close the
     * window, so a port scan or another LAN device cannot hijack the boot.
     * The other trigger is the Reset key: the platform's poll hook sets
     * p->key_entry after a 3 s hold and bw_serve() arms the service below.
     * Either way window_end is cleared: an entered service is permanent until
     * reboot or /api/boot, because a flash job must not be cut by a timer. */
    if(s->window_end&&!s->seen) {
        if(bw_string(r.method,"GET")&&bw_string(r.path,"/recover")) {
            s->seen=1;
            s->window_end=0;
            s->entry_source=1;
            if(s->p->log)s->p->log("[bootweb] entry: /recover (HTTP)\r\n");
            redirect(s,fd,"/");
        } else {
            /* A human who typed the bare address gets a pointer instead of a
             * dead end; scanners only learn that a recovery listener exists. */
            static const char msg[]=
                "<!doctype html><meta charset=utf-8><title>bootweb</title>"
                "<p>恢复服务未激活。若确需恢复，请访问 <a href=\"/recover\">/recover</a>，"
                "或按住 Reset 键 3 秒；否则设备将在窗口结束后正常启动。</p>";
            reply(s,fd,403,"text/html; charset=utf-8",msg,sizeof(msg)-1);
        }
        goto close;
    }
    if(bw_string(r.method,"GET")) {
        if(bw_string(r.path,"/")||bw_string(r.path,"/recover"))reply(s,fd,200,"text/html; charset=utf-8",bw_page,sizeof(bw_page));
        else if(bw_string(r.path,"/api/state")||bw_string(r.path,"/api/env"))state(s,fd,200);
        else if(bw_string(r.path,"/api/layouts"))layouts(s,fd);
        else if(bw_string(r.path,"/api/bootcmd"))bootcmd_get(s,fd);
        else if(bw_string(r.path,"/api/diag"))diag_run(s,fd);
        else if(bw_string(r.path,"/api/key"))key_read(s,fd);
        else if(bw_string(r.path,"/api/env/text"))env_text(s,fd);
        else if(bw_string(r.path,"/api/env/export"))env_export(s,fd);
        else if(bw_string(r.path,"/api/log"))log_tail(s,fd);
        else if(prefix(r.path,"/api/scan/"))scan_route(s,fd,r.path+sizeof("/api/scan/")-1);
        else if(prefix(r.path,"/api/read/"))read_route(s,fd,r.path+sizeof("/api/read/")-1);
        else if(prefix(r.path,"/api/dump/"))dump_route(s,fd,r.path+sizeof("/api/dump/")-1);
        else if(bw_string(r.path,"/api/audit"))audit_route(s,fd);
        else reject(s,fd,"GET route not allowed");
        goto close;
    }
    if(fast||s->task.state==BW_QUEUED||s->task.state==BW_WRITING) {reject(s,fd,"task busy");goto close;}
    if(!bw_equal(r.token,s->task.token,65)) {reject(s,fd,"invalid request token");goto close;}
    if(bw_string(r.path,"/api/upload")||bw_string(r.path,"/api/upload/stock")||
       bw_string(r.path,"/api/upload/zwrt")||
       bw_string(r.path,"/api/upload/zwrt/rebuild")||prefix(r.path,"/api/upload/restore/")||
       prefix(r.path,"/api/upload/whole/")) {
        /* Set by the /.../rebuild suffix: 强制擦除重建, i.e. skip the healthy
         * volume table and rebuild ubi0 from scratch. */
        int force=0;
        if(prefix(r.path,"/api/upload/whole/")) {
            /* Absolute-address whole-flash slice: /whole/<hex addr>/<padbad|oob>[_pad].
             * The address is a byte offset in flash (decimal or 0x hex), so a
             * single request may cross partition boundaries. The validator
             * refuses protected blocks; the executor re-checks every page. */
            const char *a=r.path+sizeof("/api/upload/whole/")-1;
            const char *m;char mbuf[16];uint64_t v=0;unsigned q=0,k=0;
            int hex=0,pad_tail=0;uint32_t mode=0;
            if(a[0]=='0'&&(a[1]=='x'||a[1]=='X')) {hex=1;q=2;}
            for(;a[q];q++) {
                unsigned d;
                if(a[q]>='0'&&a[q]<='9')d=(unsigned)(a[q]-'0');
                else if(hex&&a[q]>='a'&&a[q]<='f')d=(unsigned)(a[q]-'a'+10);
                else if(hex&&a[q]>='A'&&a[q]<='F')d=(unsigned)(a[q]-'A'+10);
                else break;
                v=v*(hex?16u:10u)+d;
                if(v>0xffffffffu)break;
            }
            if(a[q]!='/'||v>0xffffffffu||(uint32_t)v%BW_ERASE_SIZE) {
                reject(s,fd,"invalid whole-flash address (128 KiB aligned, inside flash)");goto close;}
            m=a+q+1;
            for(;m[k]&&m[k]!='/'&&k<sizeof(mbuf)-1;k++)mbuf[k]=m[k];
            mbuf[k]=0;
            if(m[k]) {reject(s,fd,"invalid whole-flash path");goto close;}
            {unsigned len=k;
             if(len>4&&bw_equal(mbuf+len-4,"_pad",4)) {pad_tail=1;mbuf[len-4]=0;}}
            if(bw_string(mbuf,"padbad"))mode=BW_RESTORE_PADBAD;
            else if(bw_string(mbuf,"oob"))mode=BW_RESTORE_OOB;
            else {reject(s,fd,"whole-flash mode must be padbad or oob");goto close;}
            discard_unconfirmed(s);
            if(s->task.state==BW_RECEIVING||s->task.state==BW_QUEUED||
               s->task.state==BW_WRITING) {
                reject(s,fd,"another task exists; explicit cancel required");goto close;}
            if((s->task.state==BW_SUCCESS||s->task.state==BW_FAILED)&&s->task.restore)
                bw_task_release(&s->task);
            s->task.restore=1;s->task.restore_range=1;s->task.restore_mode=mode;
            s->task.restore_offset=(uint32_t)v;s->task.restore_pad_tail=(uint32_t)pad_tail;
            s->task.restore_chunked=0;s->task.restore_layout=0;s->task.partition[0]=0;
            {int z=receive_task(s,fd,r.length);
             if(z==1)reject(s,fd,s->task.error);
             if(z)goto close;
             state(s,fd,s->task.state==BW_READY?200:409);}
            goto close;
        }
        if(prefix(r.path,"/api/upload/restore/")) {
            /* Raw single-partition restore (SG350H layouts): the path picks
             * the partition and optionally the mode. The JS preview picks by
             * file size, but the SIZE TABLE here is authoritative. */
            const char *name=r.path+sizeof("/api/upload/restore/")-1;
            char pname[16];unsigned j;unsigned count;uint32_t mode=BW_RESTORE_AUTO;
            uint32_t offset=0,table=s->task.layout;int chunked=0,pad_tail=0;
            const struct bw_partition *parts;
            /* Optional table prefix: /restore/stock/<part>/... or
             * /restore/zwrt/<part>/.... The page lists both SG350H tables and
             * lets the operator pick, so the write must be validated against
             * the table they looked at. Any other combination is refused. */
            if(bw_equal(name,"stock/",6)) {table=BW_LAYOUT_SG350H_STOCK;name+=6;}
            else if(bw_equal(name,"zwrt/",5)) {table=BW_LAYOUT_SG350H;name+=5;}
            if(table!=s->task.layout&&
               !((table==BW_LAYOUT_SG350H_STOCK||table==BW_LAYOUT_SG350H)&&
                 (s->task.layout==BW_LAYOUT_SG350H_STOCK||s->task.layout==BW_LAYOUT_SG350H))) {
                reject(s,fd,"partition table override requires the SG350H layouts");goto close;}
            for(j=0;name[j]&&name[j]!='/'&&j<sizeof(pname)-1;j++)pname[j]=name[j];
            pname[j]=0;
            if(name[j]&&name[j]!='/') {reject(s,fd,"partition name too long");goto close;}
            if(name[j]) {
                /* <partition>/<mode>[/<offset>]. The offset is a byte offset
                 * inside the partition and marks a SLICE of a whole-flash dump
                 * that the page cut; it may be 0 when the slice is still only
                 * part of the partition. */
                const char *m=name+j+1;char mbuf[16];unsigned k=0;
                for(;m[k]&&m[k]!='/'&&k<sizeof(mbuf)-1;k++)mbuf[k]=m[k];
                mbuf[k]=0;
                /* A "_pad" suffix is the user's explicit consent to fill the
                 * tail of the last erase block with 0xFF. It is a property of
                 * THIS request, never a default: without it an image that ends
                 * part-way into a block is refused. */
                {unsigned len=k;
                 if(len>4&&bw_equal(mbuf+len-4,"_pad",4)) {pad_tail=1;mbuf[len-4]=0;}}
                if(bw_string(mbuf,"auto"))mode=BW_RESTORE_AUTO;
                else if(bw_string(mbuf,"padbad"))mode=BW_RESTORE_PADBAD;
                else if(bw_string(mbuf,"skipbad"))mode=BW_RESTORE_SKIPBAD;
                else if(bw_string(mbuf,"oob"))mode=BW_RESTORE_OOB;
                else {reject(s,fd,"unknown restore mode");goto close;}
                if(m[k]=='/') {
                    const char *d=m+k+1;uint64_t v=0;unsigned q=0;
                    while(d[q]>='0'&&d[q]<='9'&&q<10) {v=v*10+(uint64_t)(d[q]-'0');q++;}
                    if(!q||d[q]||v>0xffffffffu) {reject(s,fd,"invalid restore offset");goto close;}
                    offset=(uint32_t)v;chunked=1;
                } else if(m[k]) {reject(s,fd,"invalid restore path");goto close;}
            }
            for(j=0;pname[j];j++)
                if(!((pname[j]>='a'&&pname[j]<='z')||(pname[j]>='0'&&pname[j]<='9')||pname[j]=='_'))
                    {reject(s,fd,"invalid partition name");goto close;}
            parts=bw_partitions(table,&count);
            if(!parts) {reject(s,fd,"raw partition restore requires an SG350H layout");goto close;}
            for(j=0;j<count;j++)if(bw_string(pname,parts[j].name))break;
            if(j==count) {reject(s,fd,"unknown partition name");goto close;}
            discard_unconfirmed(s);
            if(s->task.state==BW_RECEIVING||s->task.state==BW_QUEUED||
               s->task.state==BW_WRITING) {
                reject(s,fd,"another task exists; explicit cancel required");goto close;}
            /* A finished restore is released so the next slice of the same
             * whole-flash dump can be posted -- each slice is a separate,
             * token-bearing, explicitly confirmed upload, never a replay. A
             * finished PACKAGE task keeps its "reboot required" state. */
            if((s->task.state==BW_SUCCESS||s->task.state==BW_FAILED)&&s->task.restore)
                bw_task_release(&s->task);
            /* The parsed name/mode survive task_begin: no re-init happens on
             * this path (the task layout stays the running one). */
            bw_copy(s->task.partition,pname,(unsigned)sizeof(pname));
            s->task.restore=1;s->task.restore_mode=mode;
            s->task.restore_layout=table==s->task.layout?0:table;
            s->task.restore_offset=offset;s->task.restore_chunked=(uint32_t)chunked;
            s->task.restore_pad_tail=(uint32_t)pad_tail;
            {int z=receive_task(s,fd,r.length);
             if(z==1)reject(s,fd,s->task.error);
             if(z)goto close;
             if(s->task.state==BW_READY&&s->task.restore&&
                s->task.result.restore_mode==BW_RESTORE_SKIPBAD)count_restore_bad(s);
             state(s,fd,s->task.state==BW_READY?200:409);}
            goto close;
        }
        /* Plain /api/upload has no target-override branch, so discard the
         * stale READY task here too before arming the upload buffer. */
        discard_unconfirmed(s);
        if(!bw_string(r.path,"/api/upload")) {
            /* Cross-target upload for the SG350H: the same image serves a unit
             * on the vendor firmware and one on ZWRT, so the page can pick
             * which partition table validates the package. The /rebuild suffix
             * is the page's 强制擦除重建 tick: same validation, but the writer
             * rebuilds ubi0 instead of reusing the table it finds. */
            uint32_t lay;
            if(bw_string(r.path,"/api/upload/stock")) lay=BW_LAYOUT_SG350H_STOCK;
            else if(bw_string(r.path,"/api/upload/zwrt")) lay=BW_LAYOUT_SG350H;
            else if(bw_string(r.path,"/api/upload/zwrt/rebuild")) {
                /* Only the ZWRT target has a whole-system writer, so the
                 * rebuild suffix exists only here: a stock-validated package
                 * would be refused by bw_execute() anyway. */
                lay=BW_LAYOUT_SG350H;force=1;
            } else {
                reject(s,fd,"unknown upload target");goto close;
            }
            if(s->task.layout!=BW_LAYOUT_SG350H&&s->task.layout!=BW_LAYOUT_SG350H_STOCK) {
                reject(s,fd,"target override requires the SG350H layout");goto close;}
            discard_unconfirmed(s);
            if(s->task.state==BW_RECEIVING||s->task.state==BW_QUEUED||
               s->task.state==BW_WRITING) {
                reject(s,fd,"another task exists; explicit cancel required");goto close;}
            /* Copy base/token to the stack first: they live inside the task
             * that bw_task_init() zeroes before copying them back. */
            {char base[65],tok[65];bw_copy(base,s->task.base,65);bw_copy(tok,s->task.token,65);
             if(bw_task_init(&s->task,s->task.buffer,s->task.capacity,base,lay,tok)) {
                 reject(s,fd,"target switch failed");goto close;}}
        }
        /* Package uploads must never inherit restore dispatch from a
         * previously parsed restore path. */
        s->task.restore=0;s->task.restore_mode=0;s->task.partition[0]=0;
        s->task.restore_pad_tail=0;s->task.restore_layout=0;
        /* The rebuild tick survives until the write, which can be minutes
         * after the upload: it rides on the task, and every package upload
         * assigns it explicitly so an older forced job cannot leak in. */
        s->task.install_flags=force?BW_INSTALL_FORCE_REBUILD:0;
        {int z=receive_task(s,fd,r.length);
         if(z==1)reject(s,fd,s->task.error);
         if(z)goto close;
         state(s,fd,s->task.state==BW_READY?200:409);}
    } else if(bw_string(r.path,"/api/bootcmd")&&r.length>0) {
        /* bootcmd is text, not a partition image: read it into the (idle)
         * upload buffer, rewrite the env block, keep every other variable.
         * The block is 512 KiB and the page displays its CRC before editing. */
        char error[BW_ERROR_SIZE];char *text=(char *)s->task.buffer;size_t at=0;
        error[0]=0;
        if(s->task.layout!=BW_LAYOUT_SG350H&&s->task.layout!=BW_LAYOUT_SG350H_STOCK) {
            reject(s,fd,"bootcmd editing requires the SG350H layout");goto close;}
        if((s->writer.capabilities&(BW_REQUIRED|BW_CAP_ENV_REPAIR))!=
           (BW_REQUIRED|BW_CAP_ENV_REPAIR)) {
            reject(s,fd,"bootcmd editing gate is locked");goto close;}
        discard_unconfirmed(s);
        if(s->task.state!=BW_IDLE&&s->task.state!=BW_SUCCESS&&s->task.state!=BW_FAILED) {
            reject(s,fd,"another task exists; explicit cancel required");goto close;}
        if(r.length>BW_ENV_VALUE_MAX) {reject(s,fd,"bootcmd is longer than 1024 bytes");goto close;}
        if(s->task.state!=BW_IDLE)bw_task_release(&s->task);
        deadline=s->p->milliseconds(s->p->context)+60000u;
        while(at<(size_t)r.length) {
            size_t want=(size_t)r.length-at;int z;
            if(want>4096)want=4096;
            if(s->p->milliseconds(s->p->context)>=deadline)goto close;
            z=s->p->recv(s->p->context,fd,text+at,want,10000);
            if(z<=0||(size_t)z>want)goto close;
            at+=(size_t)z;s->p->poll(s->p->context);
        }
        text[at]=0;
        if(bw_env_set(&s->writer,BW_ENV_SG350H_BLOCK_OFFSET,
                      BW_ENV_SG350H_BLOCK_SIZE,"bootcmd",text,
                      s->p->scratch,s->p->scratch_capacity,error)) {
            reject(s,fd,error);goto close;}
        bootcmd_probe(s);
        state(s,fd,200);
    } else if(bw_string(r.path,"/api/env/text")&&r.length>0) {
        /* The whole environment as text, one `key=value` per line. Unlike the
         * bootcmd editor this REPLACES every variable -- it is the "edit the
         * listing you just read" path, so the page confirms first and says that
         * anything not in the box disappears. Text lands in the idle upload
         * buffer and the 128 KiB scratch is the rewrite work area, exactly like
         * /api/bootcmd above. */
        char error[BW_ERROR_SIZE];char *text=(char *)s->task.buffer;size_t at=0;
        error[0]=0;
        if(s->task.layout!=BW_LAYOUT_SG350H&&s->task.layout!=BW_LAYOUT_SG350H_STOCK) {
            reject(s,fd,"env editing requires the SG350H layout");goto close;}
        if((s->writer.capabilities&(BW_REQUIRED|BW_CAP_ENV_REPAIR))!=
           (BW_REQUIRED|BW_CAP_ENV_REPAIR)) {
            reject(s,fd,"env editing gate is locked");goto close;}
        discard_unconfirmed(s);
        if(s->task.state!=BW_IDLE&&s->task.state!=BW_SUCCESS&&s->task.state!=BW_FAILED) {
            reject(s,fd,"another task exists; explicit cancel required");goto close;}
        if(r.length>65536u) {reject(s,fd,"env text is longer than 64 KiB");goto close;}
        if(s->task.state!=BW_IDLE)bw_task_release(&s->task);
        deadline=s->p->milliseconds(s->p->context)+60000u;
        while(at<(size_t)r.length) {
            size_t want=(size_t)r.length-at;int z;
            if(want>4096)want=4096;
            if(s->p->milliseconds(s->p->context)>=deadline)goto close;
            z=s->p->recv(s->p->context,fd,text+at,want,10000);
            if(z<=0||(size_t)z>want)goto close;
            at+=(size_t)z;s->p->poll(s->p->context);
        }
        if(bw_env_replace_block(&s->writer,BW_ENV_SG350H_BLOCK_OFFSET,
                                BW_ENV_SG350H_BLOCK_SIZE,text,at,
                                s->p->scratch,s->p->scratch_capacity,error)) {
            reject(s,fd,error);goto close;}
        bootcmd_probe(s);
        state(s,fd,200);
    } else if(bw_string(r.path,"/api/ubi-reset/overlay")&&r.length==0) {
        /* 清空配置 (factoryreset): keep the volume table, rootfs and kernel1,
         * only drop the rootfs_data LEBs that are mapped. Runs after the reply
         * (progress via /api/state). A full "重建 UBI" is deliberately NOT
         * offered: the ZWRT sysupgrade rootfs lives in the UBI rootfs volume,
         * so formatting both halves would leave the kernel with no rootfs. */
        if(s->task.layout!=BW_LAYOUT_SG350H&&s->task.layout!=BW_LAYOUT_SG350H_STOCK) {
            reject(s,fd,"UBI reset targets the SG350H concat halves");goto close;}
        if((s->writer.capabilities&BW_REQUIRED)!=BW_REQUIRED) {
            reject(s,fd,"write gate is locked");goto close;}
        discard_unconfirmed(s);
        if(s->task.state==BW_RECEIVING||s->task.state==BW_QUEUED||
           s->task.state==BW_WRITING) {
            reject(s,fd,"another task exists; explicit cancel required");goto close;}
        s->ubi_pending=1u;s->ubi_cleared=0;
        s->phase="ubi-clear";s->done=0;
        s->total=(BW_SG350H_UBICONCAT0_SIZE+BW_SG350H_UBICONCAT1_SIZE)/BW_ERASE_SIZE;
        {struct output o;bw_zero(&o,sizeof(o));
         append(&o,"{\"ubi\":\"accepted\",\"mode\":\"overlay\",\"blocks\":");
         number(&o,s->total);
         append(&o,"}");
         reply(s,fd,202,"application/json; charset=utf-8",o.data,o.n);}
    } else if(bw_string(r.path,"/api/confirm")) {
        size_t at=0,split=0;uint64_t id=0;
        if(!enabled(s)||r.length>=sizeof(body)||r.length<67) {reject(s,fd,"write evidence gates locked / invalid confirmation");goto close;}
        while(at<r.length) {int z;if(s->p->milliseconds(s->p->context)>=deadline)goto close;
            z=s->p->recv(s->p->context,fd,body+at,(size_t)r.length-at,5000);if(z<=0||(size_t)z>r.length-at)goto close;at+=(size_t)z;}
        while(split<at&&body[split]!='\n')split++;
        if(split==at||bw_decimal((uint8_t *)body,split,&id)||at!=split+66||body[at-1]!='\n') {reject(s,fd,"invalid confirmation body");goto close;}
        body[at-1]=0;
        if(bw_task_confirm(&s->task,id,body+split+1,r.token))reject(s,fd,s->task.error);
        else state(s,fd,202); /* execution is after close, even if reply disconnects */
    } else if(bw_string(r.path,"/api/env-repair")&&r.length==0) {
        char error[BW_ERROR_SIZE];error[0]=0;
        /* The template is the 128 KiB D840N block with envver. The SG350H env is
         * 512 KiB of vendor variables with the CRC over the whole block, so
         * laying the template over its head would destroy the rest of the list
         * (and every vendor setting with it). Editing bootcmd is the only env
         * write on that board -- even when the adapter opens BW_CAP_ENV_REPAIR
         * for it. */
        if(s->task.layout==BW_LAYOUT_SG350H||s->task.layout==BW_LAYOUT_SG350H_STOCK) {
            reject(s,fd,"env template repair does not apply to the SG350H 512 KiB env; edit bootcmd instead");goto close;}
        if(!(s->writer.capabilities&BW_CAP_ENV_REPAIR)) {reject(s,fd,"env repair gate is locked");goto close;}
        if(bw_env_repair(&s->writer,s->task.token,s->p->scratch,s->p->scratch_capacity,error)) {
            reject(s,fd,error);goto close;
        }
        s->env_known=!bw_env_check(&s->writer,s->p->scratch,s->p->scratch_capacity,&s->env,error);
        state(s,fd,200);
    } else if(bw_string(r.path,"/api/upgrade")||prefix(r.path,"/api/upgrade/")) {
        size_t at=0;char sha[65];uint32_t target=BW_SG350H_BOOTWEB_OFFSET;
        if(s->task.layout!=BW_LAYOUT_SG350H&&s->task.layout!=BW_LAYOUT_SG350H_STOCK) {
            reject(s,fd,"self-upgrade requires the SG350H layout");goto close;}
        /* Advanced target: /api/upgrade/<decimal byte offset>. Same decimal
         * path style as restore; the real range/alignment gate is in
         * bw_self_upgrade(), which never writes outside the bootweb window. */
        if(prefix(r.path,"/api/upgrade/")) {
            const char *num=r.path+sizeof("/api/upgrade/")-1;uint64_t v=0;unsigned q=0;
            while(num[q]>='0'&&num[q]<='9'&&q<10) {v=v*10+(uint64_t)(num[q]-'0');q++;}
            if(!q||num[q]||v>0xffffffffu) {reject(s,fd,"invalid upgrade target");goto close;}
            target=(uint32_t)v;
            /* Snap UP to the erase block before echoing it back: the accepted
             * response must name the address that is actually written, and
             * bw_self_upgrade() repeats the same ceil (idempotent). 64-bit
             * math so a bogus 0xffffffff cannot wrap back into the window. */
            {uint64_t up=((uint64_t)target+BW_ERASE_SIZE-1)/BW_ERASE_SIZE*BW_ERASE_SIZE;
             target=up>0xffffffffu?0xffffffffu:(uint32_t)up;}
        }
        discard_unconfirmed(s);
        if(s->task.state==BW_RECEIVING||s->task.state==BW_VALIDATING||
           s->task.state==BW_READY||s->task.state==BW_QUEUED||s->task.state==BW_WRITING) {
            reject(s,fd,"another task exists; explicit cancel required");goto close;}
        if(r.length<BW_UPGRADE_HDR+1||r.length>BW_UPGRADE_HDR+BW_UPGRADE_MAX) {
            reject(s,fd,"bootweb image length invalid");goto close;}
        at=0;deadline=s->p->milliseconds(s->p->context)+300000u;
        while(at<(size_t)r.length) {
            size_t want=(size_t)r.length-at;int z;if(want>65536)want=65536;
            if(s->p->milliseconds(s->p->context)>=deadline)goto close;
            z=s->p->recv(s->p->context,fd,s->task.buffer+at,want,30000);
            if(z<=0||(size_t)z>want)goto close;
            at+=(size_t)z;s->p->poll(s->p->context);
        }
        if(bw_upgrade_validate(s->task.buffer,(size_t)r.length,error)) {
            reject(s,fd,error);goto close;}
        bw_sha256(s->task.buffer,(size_t)r.length,sha);
        s->upgrade_pending=1;s->upgrade_len=(uint32_t)r.length;s->upgrade_target=target;
        s->phase="upgrade";s->done=0;s->total=(uint32_t)r.length;
        {struct output o;bw_zero(&o,sizeof(o));
         append(&o,"{\"upgrade\":\"accepted\",\"sha256\":\"");append(&o,sha);
         append(&o,"\",\"target\":\"0x");
         {char hex[9];unsigned k=0,started=0,i;
          for(i=0;i<8;i++) {
            unsigned shift=28-4*i,nib=(target>>shift)&15;
            if(!started&&!nib&&i<7)continue;
            started=1;hex[k++]=(char)(nib<10?'0'+nib:'a'+nib-10);
          }
          hex[k]=0;append(&o,hex);}
         append(&o,"\",\"note\":\"镜像校验通过，正在写入目标地址并回读校验；失败请用 TTL + tftp 恢复。进度见 /api/state 的 phase。\"}");
         reply(s,fd,202,"application/json; charset=utf-8",o.data,o.n);}
    } else if(bw_string(r.path,"/api/ram-boot")) {
        /* One-shot RAM boot: upload a ZTE-wrapped initramfs FIT, validate it
         * with the SAME validator an upload/confirm uses, then hand the FIT
         * span to the adapter's do_bootm after the 202 reply. No flash write,
         * no env change; a power cycle returns to the installed system. The
         * adapter is NULL on every test/host build, so this fails closed. */
        size_t fit_ofs=0,fit_len=0,at=0;char sha[65];
        struct bw_result vr;char v_err[BW_ERROR_SIZE];
        if(!s->p->ram_boot||(s->task.layout!=BW_LAYOUT_SG350H&&
           s->task.layout!=BW_LAYOUT_SG350H_STOCK)) {
            reject(s,fd,"RAM boot is unavailable on this adapter/layout");goto close;}
        discard_unconfirmed(s);
        if(s->task.state==BW_RECEIVING||s->task.state==BW_VALIDATING||
           s->task.state==BW_READY||s->task.state==BW_QUEUED||s->task.state==BW_WRITING) {
            reject(s,fd,"another task exists; explicit cancel required");goto close;}
        if(r.length<512||r.length>BW_MAX_UPLOAD) {
            reject(s,fd,"RAM boot image length invalid");goto close;}
        at=0;{uint64_t deadline=s->p->milliseconds(s->p->context)+300000u;
        while(at<(size_t)r.length) {
            size_t want=(size_t)r.length-at;int z;if(want>65536)want=65536;
            if(s->p->milliseconds(s->p->context)>=deadline)goto close;
            z=s->p->recv(s->p->context,fd,s->task.buffer+at,want,30000);
            if(z<=0||(size_t)z>want)goto close;
            at+=(size_t)z;s->p->poll(s->p->context);
        }}
        if(bw_validate_runtime(s->task.buffer,(size_t)r.length,s->task.layout,&vr,v_err)) {
            /* A bare .itb straight from the build has no ZTE slot container --
             * and RAM boot needs none, since nothing reaches flash. Only the
             * FIT itself has to be a bootable initramfs, which bw_ram_fit_span
             * proves below. A wrapped image still goes through the flash
             * validator, where the single-slot/rootfs semantics matter. */
            if(!((size_t)r.length>=8&&bw_be32(s->task.buffer)==0xd00dfeed)) {
                reject(s,fd,v_err);goto close;}
        } else if(vr.kind!=BW_SYSTEM||vr.root_generated||vr.count!=1) {
            reject(s,fd,"RAM boot needs a single-slot initramfs image (no rootfs)");goto close;}
        if(bw_ram_fit_span(s->task.buffer,(size_t)r.length,&fit_ofs,&fit_len,v_err)) {
            reject(s,fd,v_err);goto close;}
        bw_sha256(s->task.buffer+fit_ofs,fit_len,sha);
        s->ram_fit=s->task.buffer+fit_ofs;s->ram_fit_len=fit_len;s->ram_boot_pending=1;
        s->phase="ram-boot";s->done=0;s->total=(uint32_t)fit_len;
        {struct output o;bw_zero(&o,sizeof(o));
         append(&o,"{\"ram_boot\":\"accepted\",\"sha256\":\"");append(&o,sha);
         append(&o,"\",\"note\":\"镜像校验通过，正在从内存引导；本轮不写 Flash，掉电或重启回到已安装系统。\"}");
         reply(s,fd,202,"application/json; charset=utf-8",o.data,o.n);}
    } else if(bw_string(r.path,"/api/cancel")&&r.length==0) {
        if(bw_task_cancel(&s->task,r.token))reject(s,fd,s->task.error);else state(s,fd,200);
    } else if(bw_string(r.path,"/api/boot")&&r.length==0) {
        /* "Start the installed system": leave the service cleanly so U-Boot
         * continues the bootcmd that launched this image. No flash write, no
         * reset; refused while a flash task is in flight. */
        if(s->task.state==BW_QUEUED||s->task.state==BW_WRITING||
           s->task.state==BW_RECEIVING) {reject(s,fd,"task in progress");goto close;}
        state(s,fd,202);s->p->close(s->p->context,fd);s->boot_requested=1;return;
    } else if(bw_string(r.path,"/api/reboot")&&r.length==0&&s->p->reboot&&
              (s->p->nand.capabilities&BW_REQUIRED)==BW_REQUIRED) {
        state(s,fd,202);s->p->close(s->p->context,fd);s->p->reboot(s->p->context);return;
    } else reject(s,fd,"POST route/body not allowed");
close:
    s->p->close(s->p->context,fd);
}
static void report_progress(void *ctx,const char *phase,uint32_t done,uint32_t total) {
    struct server *s=ctx;s->phase=phase;s->done=done;s->total=total;
    if(s->p->nand.progress)s->p->nand.progress(s->p->nand.context,phase,done,total);
    serve_one(s,1);
}
static int bad(void *v,uint32_t off) {struct server *s=v;return s->p->nand.is_bad(s->p->nand.context,off);}
static int read_nand(void *v,uint32_t off,void *p,size_t n) {struct server *s=v;return s->p->nand.read(s->p->nand.context,off,p,n);}
static int erase(void *v,uint32_t off) {struct server *s=v;return s->p->nand.erase(s->p->nand.context,off);}
static int write_page(void *v,uint32_t off,const void *p) {struct server *s=v;return s->p->nand.write_page(s->p->nand.context,off,p);}
static int verify_boot(void *v,const void *p,size_t n) {struct server *s=v;return s->p->nand.verify_boot?s->p->nand.verify_boot(s->p->nand.context,p,n):-1;}
static void watchdog(void *v) {struct server *s=v;s->p->poll(s->p->context);if(s->p->nand.watchdog)s->p->nand.watchdog(s->p->nand.context);}
int bw_serve(struct bw_platform *p) {
    struct server s;char base[65];const struct bw_layout_info *li;
    if(!p||!p->listen||!p->accept||!p->recv||!p->send||!p->close||!p->poll||!p->milliseconds||!p->nand.read||
       !p->nand.is_bad||!p->nand.erase||!p->nand.write_page||!p->scratch||p->scratch_capacity<BW_ERASE_SIZE)return -1;
    bw_zero(&s,sizeof(s));s.p=p;s.phase="idle";
    /* The installed partition table decides the legal write spans AND the code
     * fingerprint window, so it must be read first. D840N V13 keeps its DTB at
     * 0x1300000. F7005 stores no partition DTB on flash: its layout comes from
     * the build and the base fingerprint still fails closed. */
    {uint8_t hdr[40];uint32_t total,lay;int ok=-1;unsigned i;
     static const uint32_t dtbs[1]={0x1300000u};
     for(i=0;i<1&&ok;i++) {
         if(p->nand.read(p->nand.context,dtbs[i],hdr,sizeof(hdr))||bw_be32(hdr)!=0xd00dfeed)continue;
         total=bw_be32(hdr+4);
         if(total<40||total>0x100000||total>p->upload_capacity)continue;
         if(p->nand.read(p->nand.context,dtbs[i],p->upload,total))continue;
         if(bw_fdt_detect(p->upload,total,&lay))continue;
         p->layout=lay;ok=0;
     }
     if(ok){
#if BW_PLATFORM_F7005
         /* RAM-trial build: the rebuilt 7-partition table is not in flash yet,
          * so the live DTB still describes the stock layout. The probe already
          * selected F7005 (layout 1) and every write stays locked (capabilities=0). */
         if(p->layout!=BW_LAYOUT_F7005)return -1;
#elif BW_PLATFORM_SG350H
         /* SG350H keeps its DTB inside the kernel1 FIT, so there is no
          * standalone DTB slot to probe yet: the build names the layout
          * (layout 2) and every write stays locked. */
         /* The same RAM image must serve a unit still running the vendor
          * firmware and one already converted to ZWRT: both tables are the
          * SG350H flash, only the partition names differ. Every write stays
          * locked in this build either way. */
         if(p->layout!=BW_LAYOUT_SG350H&&p->layout!=BW_LAYOUT_SG350H_STOCK)return -1;
#else
         return -1;
#endif
     }
    }
    li=bw_layout_info(p->layout);
    if(!li||!li->base_sha256[0])return -1;
    /* Installed fingerprint comes from fixed ECC reads, never from HTTP input. */
    {struct bw_hash h;uint32_t off;bw_hash_init(&h);
     for(off=li->base_offset;off<li->base_offset+li->base_size;off+=BW_ERASE_SIZE) {
         p->poll(p->context);if(p->nand.read(p->nand.context,off,p->scratch,BW_ERASE_SIZE))return -1;
         bw_hash_add(&h,p->scratch,BW_ERASE_SIZE);
     }bw_hash_end(&h,base);}
    /* The installed-code fingerprint decides whether this image may touch the
     * flash at all: it fails closed, there is no "unknown board, try anyway". */
    s.base_known=(uint32_t)bw_base_known(p->layout,base);
    if(!s.base_known)return -1;
    if(bw_task_init(&s.task,p->upload,p->upload_capacity,base,p->layout,p->token))return -1;    s.writer.context=&s;s.writer.capabilities=p->nand.capabilities;s.writer.is_bad=bad;s.writer.read=read_nand;
    s.writer.erase=erase;s.writer.write_page=write_page;s.writer.verify_boot=verify_boot;s.writer.watchdog=watchdog;s.writer.progress=report_progress;
    /* Spare size of the part in the socket: an OOB dump is only valid for the
     * carrier it came from, so both validation and the page use this, never a
     * compiled-in 64/128 pair. */
    s.writer.oob_bytes=p->nand.oob_bytes;s.task.chip_oob=p->nand.oob_bytes;
    bw_zero(&s.env,sizeof(s.env));s.env.needs_repair=1;
    /* The SG350H env is 512 KiB at 0x180000 with the CRC over the whole
     * block and no envver. bw_env_check_at() only knows the 128 KiB block of
     * the retired D840N table, so it must not run here: its verdict would be a
     * false needs_repair, and the template repair behind it would erase
     * 512 KiB of vendor variables with a foreign list. Check the block
     * read-only with its own CRC instead, so the page can show the real state
     * before the operator opens the bootcmd editor. */
    {char env_error[BW_ERROR_SIZE];env_error[0]=0;
     s.env_known=!bw_env_check_block(&s.writer,BW_ENV_SG350H_OFFSET,BW_ENV_SG350H_SIZE,
                                     p->scratch,p->scratch_capacity,&s.env,env_error);
     /* Keep the reason: "env block read failed" (ECC) and "env bad-block
      * query failed" (-1 from is_bad) look identical on the page otherwise. */
     {size_t k=0;while(env_error[k]&&k+1<sizeof(s.env_error)){s.env_error[k]=env_error[k];k++;}s.env_error[k]=0;}
     bootcmd_probe(&s);}
    if(p->listen(p->context,BW_IPV4,BW_PORT))return -1;
    bw_set_poll(watchdog,&s);
    /* Only the unattended entry gets a window: the explicit `serve` flag
     * leaves window_ms at 0, so the service never times out. */
    if(p->window_ms&&p->milliseconds) {
        s.window_end=p->milliseconds(p->context)+p->window_ms;
        /* Only the rx_alive() slide may move the deadline, and only up to the
         * cap. Without that callback both stay as they always were. */
        s.window_cap=s.window_end+BW_LINK_WAIT_MS;
    }
    for(;;) {
        if(p->stop_requested&&p->stop_requested(p->context))break;
        p->poll(p->context);
        /* The adapter samples Reset inside its poll hook (the same loop that
         * pumps lwIP), so a 3 s hold arms the service even while a slow HTTP
         * body is arriving. /recover and the key are parallel, not sequential,
         * and both use this one window. */
        if(s.window_end&&!s.seen&&p->key_entry) {
            s.seen=1;s.window_end=0;s.entry_source=2;
            if(p->log)p->log("[bootweb] entry: reset-key (service armed by the button)\r\n");
        }
        serve_one(&s,0);
        if(s.upgrade_pending) {
            char uerr[BW_ERROR_SIZE];uerr[0]=0;
            s.upgrade_pending=0;
            /* Runs outside serve_one: progress callbacks may accept new
             * connections and report the upgrade phases. */
            if(bw_self_upgrade(s.task.buffer,(size_t)s.upgrade_len,s.task.layout,
                               s.upgrade_target,&s.writer,p->scratch,p->scratch_capacity,uerr)) {
                s.phase="upgrade-failed";
                {unsigned j;for(j=0;j<sizeof(s.task.error)-1&&uerr[j];j++)s.task.error[j]=uerr[j];
                 s.task.error[j]=0;}
            } else s.phase="upgrade-done";
            /* The image at 0x4300000 is now this one: re-ask whether bootcmd
             * actually loads it, so the page can offer the missing chain
             * immediately instead of after the next reboot. */
            if(bw_string(s.phase,"upgrade-done"))bootcmd_probe(&s);
        }
        if(s.ubi_pending) {
            char uerr[BW_ERROR_SIZE];uint32_t skipped=0;
            s.ubi_pending=0;uerr[0]=0;
            /* 清空配置: only the mapped overlay LEBs go away. */
            if(bw_sg350h_clear_overlay(&s.writer,p->scratch,p->scratch_capacity,
                                       &skipped,uerr)) {
                s.phase="ubi-clear-failed";s.ubi_cleared=0;
                {unsigned j;for(j=0;j<sizeof(s.task.error)-1&&uerr[j];j++)s.task.error[j]=uerr[j];
                 s.task.error[j]=0;}
                /* Publish the failure the same way the success publishes
                 * itself, so a page poll sees it without a full cycle. */
                report_progress(&s,"ubi-clear-failed",s.done,s.total);
            } else {
                s.ubi_cleared=skipped;s.phase="ubi-clear-done";s.done=s.total;
                report_progress(&s,"ubi-clear-done",s.total,s.total);
            }
        }
        if(s.task.state==BW_QUEUED)bw_task_run(&s.task,&s.writer,p->scratch,p->scratch_capacity);
        /* One-shot RAM boot runs last: do_bootm never returns on success. Drop
         * the poll callback while still in this frame so no U-Boot/LWIP hook
         * is left pointing at a dead stack after the jump. */
        if(s.ram_boot_pending) {
            s.ram_boot_pending=0;
            bw_set_poll(0,0);
            /* do_bootm never returns once it has jumped. Any return means the
             * adapter refused or the jump failed: fall back to bootcmd. */
            s.phase="ram-boot-failed";
            if(p->ram_boot)p->ram_boot(p->context,s.ram_fit,s.ram_fit_len);
            break;
        }
        /* Hand-back points, both deliberately AFTER any queued task has run:
         * never abandon an erase/write that the operator already confirmed. */
        if(s.boot_requested) {s.phase="boot";break;}
        /* While the adapter reports that no frame can arrive yet (the PHY is
         * still negotiating, which on the SG350H lan1 outlasts a fixed window
         * after a reboot out of Linux), the deadline is slid forward so the
         * full window survives until the receive path is alive. Bounded by
         * window_cap: a device with no cable boots after window_ms +
         * BW_LINK_WAIT_MS instead of hanging. Only a platform that publishes
         * rx_alive() gets this; without it the deadline is fixed. */
        if(s.window_end&&!s.seen&&p->rx_alive&&!p->rx_alive(p->context)) {
            uint64_t slide=p->milliseconds(p->context)+p->window_ms;
            if(slide>s.window_cap)slide=s.window_cap;
            if(slide>s.window_end)s.window_end=slide;
        }
        /* An unarmed window that expires is a normal boot. Once armed,
         * window_end is 0, so an active recovery session is never cut.
         * Exception: the Reset key is physically down. A press that began
         * inside the window must be allowed to reach the full hold even if
         * the deadline passes mid-press (e.g. pressed at second 8, complete
         * at second 11). Defer the close until the key is released -- the
         * poll hook arms key_entry at 3 s, otherwise an early release drops
         * key_down and the deadline takes effect on the next loop. Only the
         * hardware poll can set key_down; no HTTP request can. */
        if(s.window_end&&!s.seen&&!p->key_down&&
           p->milliseconds(p->context)>=s.window_end) {
            s.phase="window-closed";break;
        }
    }
    /* Do not leave a callback to this stack frame after a RAM-only exit. */
    bw_set_poll(0,0);return 0;
}
