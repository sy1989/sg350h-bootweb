/* SPDX-License-Identifier: GPL-2.0-only */
#include "internal.h"
struct tree {const uint8_t *p,*str;size_t total,begin,end,strings;};
typedef int (*visit)(void *,const char *,const char *,const uint8_t *,size_t);
static size_t slen(const char *p) {size_t n=0;while(p[n])n++;return n;}
static int zeros(const uint8_t *p,size_t n) {while(n--)if(*p++)return 0;return 1;}
static int in_range(size_t off,size_t n,size_t total) {return off<=total && n<=total-off;}
static int overlap(size_t a,size_t n,size_t b,size_t m) {return a<b+m && b<a+n;}
static int open_tree(struct tree *t,const uint8_t *p,size_t len) {
    uint32_t st,sz,ss,ns,rv,v,compat;size_t r;
    if(len<40||bw_be32(p)!=0xd00dfeed)return -1;
    t->total=bw_be32(p+4);st=bw_be32(p+8);ss=bw_be32(p+12);rv=bw_be32(p+16);
    v=bw_be32(p+20);compat=bw_be32(p+24);ns=bw_be32(p+32);sz=bw_be32(p+36);
    if(t->total<40||t->total>len||!zeros(p+t->total,len-t->total)||v!=17||compat>17||compat<16||
       st<40||ss<40||rv<40||(st&3)||(rv&7)||!in_range(st,sz,t->total)||
       !in_range(ss,ns,t->total)||overlap(st,sz,ss,ns))return -1;
    for(r=rv;in_range(r,16,t->total);r+=16) {
        if(overlap(r,16,st,sz)||overlap(r,16,ss,ns))return -1;
        if(zeros(p+r,16))break;
    }
    if(!in_range(r,16,t->total))return -1;
    t->p=p;t->str=p+ss;t->begin=st;t->end=st+sz;t->strings=ns;return 0;
}
/* Bounded structure walk. Reject multiple roots and properties after children.
 * Every queried security-relevant property rejects duplicates; partition path
 * and label uniqueness is checked by the fixed target/alias pass below. */
static int walk(struct tree *t,visit fn,void *ctx) {
    char path[512];size_t lens[32],pos=t->begin,plen=0;int depth=-1,ended=0;
    unsigned nodes=0,roots=0,children_started[32];
    path[0]=0;
    while(pos+4<=t->end) {
        uint32_t tag=bw_be32(t->p+pos);pos+=4;
        if(tag==1) {
            size_t start=pos,n;
            if(depth>=0)children_started[depth]=1;
            while(pos<t->end&&t->p[pos]) {if(t->p[pos]<0x20||t->p[pos]=='/')return -1;pos++;}
            if(pos==t->end||++depth>=32||++nodes>2048)return -1;
            if(!depth&&roots++)return -1;
            children_started[depth]=0;
            n=pos-start;pos=(pos+4)&~(size_t)3;
            if(pos>t->end || (!depth&&n) || (depth&&!n) || plen+n+2>sizeof(path))return -1;
            lens[depth]=plen;
            if(depth) {path[plen++]='/';bw_copy(path+plen,t->p+start,n);plen+=n;path[plen]=0;}
            if(fn(ctx,path,0,0,0))return -1;
        } else if(tag==2) {
            if(depth<0)return -1;plen=lens[depth--];path[plen]=0;
        } else if(tag==3) {
            uint32_t size,off;size_t name_end;
            if(depth<0||children_started[depth]||pos+8>t->end)return -1;
            size=bw_be32(t->p+pos);off=bw_be32(t->p+pos+4);pos+=8;
            if(off>=t->strings||!in_range(pos,size,t->end))return -1;
            for(name_end=off;name_end<t->strings&&t->str[name_end];name_end++){}
            if(name_end==t->strings||name_end==off)return -1;
            if(fn(ctx,path,(const char *)t->str+off,t->p+pos,size))return -1;
            pos=(pos+size+3)&~(size_t)3;if(pos>t->end)return -1;
        } else if(tag==4) { /* FDT_NOP */
        } else if(tag==9) {if(depth!=-1||nodes==0)return -1;ended=1;break;}
        else return -1;
        if(!(pos&0xfffu))bw_poll();
    }
    return ended&&zeros(t->p+pos,t->end-pos)?0:-1;
}
struct query {const char *path,*name;const uint8_t *value;size_t size;unsigned found,nodes;};
static int query_cb(void *v,const char *path,const char *name,const uint8_t *data,size_t n) {
    struct query *q=v;
    if(!name&&bw_string(path,q->path)) {if(q->nodes++)return -1;return 0;}
    if(name&&bw_string(path,q->path)&&bw_string(name,q->name)) {if(q->found++)return -1;q->value=data;q->size=n;}
    return 0;
}
static int get(struct tree *t,const char *path,const char *name,struct query *q) {
    q->path=path;q->name=name;q->value=0;q->size=0;q->found=0;q->nodes=0;
    return walk(t,query_cb,q);
}
static int string_list_count(const uint8_t *p,size_t n,const char *want) {
    size_t at=0,w=slen(want);int found=0;
    if(!n)return -1;
    while(at<n) {
        size_t end=at;while(end<n&&p[end])end++;
        if(end==n||end==at)return -1;
        if(end-at==w&&bw_equal(p+at,want,w))found++;
        at=end+1;
    }
    return found;
}
static int string_list(const uint8_t *p,size_t n,const char *want) {return string_list_count(p,n,want)==1;}
struct discovery {char parent[384],children[16][512];unsigned parents,count;};
static int children(void *v,const char *path,const char *name,const uint8_t *p,size_t n) {
    struct discovery *d=v;size_t len=slen(d->parent),i;(void)p;(void)n;
    if(name||slen(path)<=len+1||!bw_equal(path,d->parent,len)||path[len]!='/')return 0;
    for(i=len+1;path[i];i++)if(path[i]=='/')return 0;
    if(d->count==16)return -1;
    bw_copy(d->children[d->count++],path,slen(path)+1);return 0;
}
static int enabled(struct tree *t,const char *path,struct query *q) {
    if(get(t,path,"status",q))return 0;
    return !q->found||(q->size==5&&bw_equal(q->value,"okay",5))||(q->size==3&&bw_equal(q->value,"ok",3));
}
/* The SG350H DTBs publish their flash map as one or more "fixed-partitions"
 * subnodes (the ZWRT DTB has a single 7-entry table; the stock DTB has
 * /part@256 and /part@128 pointing at the same node type). Collect every node
 * that declares fixed-partitions, then validate the table that matches the
 * selected layout. */
struct sgtables {unsigned count;char path[4][384];};
/* /dev/mtdN is DT order on this board; an mtdN alias would renumber it, so any
 * alias at all is refused instead of being silently accepted. */
static int no_mtd_alias(void *v,const char *path,const char *name,const uint8_t *p,size_t n) {
    unsigned *count=v;(void)p;(void)n;
    if(!name||!bw_string(path,"/aliases")||slen(name)<3||!bw_equal(name,"mtd",3))return 0;
    ++*count;return -1;
}
static int sg_tables(void *v,const char *path,const char *name,const uint8_t *p,size_t n) {
    struct sgtables *d=v;int count;
    if(!name||!bw_string(name,"compatible"))return 0;
    count=string_list_count(p,n,"fixed-partitions");
    if(count<0||count>1)return -1;
    if(!count)return 0;
    if(d->count==4)return -1;
    bw_copy(d->path[d->count++],path,slen(path)+1);
    return 0;
}
/* /ubi-concat and /ubi-concat-spi (whichever controller the kernel booted on). */
static int concat_view(const char *path) {return bw_equal(path,"/ubi-concat",11);}
static int sg350h(struct tree *t,char *error) {
    static const char *names[7]={"boot","ubiconcat0","kernel1","others",
                                 "parameter tags","ubiconcat1","GN25L95_datas"};
    static const uint32_t offs[7]={BW_SG350H_BOOT_OFFSET,BW_SG350H_UBICONCAT0_OFFSET,
        BW_SG350H_KERNEL1_OFFSET,BW_SG350H_OTHERS_OFFSET,BW_SG350H_TAGS_OFFSET,
        BW_SG350H_UBICONCAT1_OFFSET,BW_SG350H_VID_OFFSET};
    static const uint32_t sizes[7]={BW_SG350H_BOOT_SIZE,BW_SG350H_UBICONCAT0_SIZE,
        BW_SG350H_KERNEL1_SIZE,BW_SG350H_OTHERS_SIZE,BW_SG350H_TAGS_SIZE,
        BW_SG350H_UBICONCAT1_SIZE,BW_SG350H_VID_SIZE};
    struct sgtables tb;struct discovery d;struct query q;char ancestor[384];size_t len;
    unsigned i,j,phys=0,concat=0,mtd=0;
    bw_zero(&tb,sizeof(tb));
    if(walk(t,sg_tables,&tb)||tb.count<1||tb.count>4)
        return bw_fail(error,"invalid/ambiguous FDT partition tree");
    if(get(t,"","compatible",&q)||!q.found||!string_list(q.value,q.size,BW_FDT_SG350H))
        return bw_fail(error,"wrong FDT board");
    if(get(t,"/chosen","bootargs",&q)||q.found)
        return bw_fail(error,"FDT must not carry bootargs (U-Boot env owns them)");
    if(walk(t,no_mtd_alias,&mtd))return bw_fail(error,"unexpected mtd alias");
    for(i=0;i<tb.count;i++) {
        if(get(t,tb.path[i],"#address-cells",&q)||!q.found||q.size!=4||bw_be32(q.value)!=1||
           get(t,tb.path[i],"#size-cells",&q)||!q.found||q.size!=4||bw_be32(q.value)!=1)
            return bw_fail(error,"unsupported FDT partition cells");
        if(!enabled(t,tb.path[i],&q))return bw_fail(error,"disabled FDT table");
        bw_copy(ancestor,tb.path[i],slen(tb.path[i])+1);
        for(;;) {
            if(!enabled(t,ancestor,&q))return bw_fail(error,"disabled FDT flash ancestor");
            len=slen(ancestor);if(!len)break;
            while(len&&ancestor[len-1]!='/')len--;
            ancestor[len?len-1:0]=0;
        }
        bw_zero(&d,sizeof(d));
        bw_copy(d.parent,tb.path[i],slen(tb.path[i])+1);
        if(walk(t,children,&d))return bw_fail(error,"invalid/ambiguous FDT partition tree");
        if(concat_view(tb.path[i])) {
            /* One 211 MiB ubi device over the two physical halves. */
            if(++concat>2)return bw_fail(error,"FDT repeats the ubi concat view");
            if(d.count!=1||get(t,d.children[0],"label",&q)||!q.found||q.size!=4||
               !bw_equal(q.value,"ubi",4)||get(t,d.children[0],"reg",&q)||!q.found||
               q.size!=8||bw_be32(q.value)!=0||bw_be32(q.value+4)!=BW_SG350H_UBI_SIZE)
                return bw_fail(error,"FDT ubi concat view mismatch");
            continue;
        }
        if(++phys>2)return bw_fail(error,"FDT repeats the NAND partition table");
        if(d.count!=7)return bw_fail(error,"FDT must describe exactly 7 partitions");
        for(j=0;j<7;j++) {
            if(get(t,d.children[j],"label",&q)||!q.found||q.size!=slen(names[j])+1||
               !bw_equal(q.value,names[j],q.size))
                return bw_fail(error,"FDT partition order/label changed");
            if(get(t,d.children[j],"reg",&q)||!q.found||q.size!=8||
               bw_be32(q.value)!=offs[j]||bw_be32(q.value+4)!=sizes[j])
                return bw_fail(error,"FDT layout mismatch (boot/ubiconcat0/kernel1/others/tags/ubiconcat1/GN25L95)");
            if(!enabled(t,d.children[j],&q))return bw_fail(error,"disabled FDT partition");
            /* No read-only enforcement: the property only changes how the
             * flashed system mounts these partitions, and what runs on the
             * device afterwards is the owner's business. This writer never
             * touches boot/others/tags/vid regardless, so protection here
             * would not add anything but would reject legitimate builds
             * whose DTB omits the flag. */
        }
    }
    if(!phys)return bw_fail(error,"FDT carries no NAND partition table");
    return 0;
}
/* --- layout 3: SG350H vendor firmware table ------------------------------
 * The stock DTB describes the flash completely differently from ZWRT:
 *   /soc/nand@01000000/partitions  compatible "dynamic-partitions"
 *                                  partitions = <phandle of /part@256>,
 *                                               <phandle of /part@128>
 *   /part@256/partition@*          15 nodes (whole + 14 partitions), 256 MiB
 *   /part@128/partition@*          7 nodes, the 128 MiB SKU (not validated)
 * There are no mtd aliases and /chosen carries the vendor cmdline. The two
 * SKUs are told apart by the "whole" reg size, so the 256 MiB table is
 * selected by structure rather than by node name (/part@256 is not stable
 * across vendor drops). Every node of that table is checked against the
 * measured env mtdparts values. */
struct stocktab {char path[4][384];unsigned count;};
static int stock_tables(void *v,const char *path,const char *name,const uint8_t *p,size_t n) {
    struct stocktab *d=v;size_t i,len,cut=0;
    if(!name||!bw_string(name,"label"))return 0;
    if(n!=6||!bw_equal(p,"whole",5)||p[5])return 0;
    len=slen(path);
    for(i=0;i<len;i++)if(path[i]=='/')cut=i;
    if(!cut||cut>=sizeof(d->path[0]))return 0;
    for(i=0;i<d->count;i++)
        if(slen(d->path[i])==cut&&bw_equal(d->path[i],path,cut))return 0;
    if(d->count==4)return -1;
    bw_copy(d->path[d->count],path,cut);
    d->path[d->count][cut]=0;
    d->count++;
    return 0;
}
static int dynamic_partitions(void *v,const char *path,const char *name,const uint8_t *p,size_t n) {
    unsigned *count=v;(void)path;
    if(name&&bw_string(name,"compatible")&&string_list_count(p,n,"dynamic-partitions")==1)(*count)++;
    return 0;
}
static int sg350h_stock(struct tree *t,char *error) {
    static const char *names[15]={"whole","boot","parameter tags","kernel0",
        "middleware","usercfg","kernel1","others","wlan","phoneapp0","osgi0",
        "plugin_data","osgi1","phoneapp1","GN25L95_datas"};
    static const uint32_t offs[15]={0,0x0,0x4800000,0x200000,0x5400000,0x4c00000,
        0x2200000,0x4200000,0x5800000,0x5c00000,0x6000000,0x9c00000,
        0x7e00000,0x5e00000,0xff00000};
    static const uint32_t sizes[15]={0x10000000,0x200000,0x400000,0x2000000,
        0x400000,0x800000,0x2000000,0x600000,0x400000,0x200000,0x1e00000,
        0x6300000,0x1e00000,0x200000,0x100000};
    struct stocktab tb;struct discovery d;struct query q;
    unsigned i,j,dyn=0,phys=0;
    bw_zero(&tb,sizeof(tb));
    if(get(t,"","compatible",&q)||!q.found||!string_list(q.value,q.size,BW_FDT_SG350H_STOCK))
        return bw_fail(error,"wrong FDT board");
    if(walk(t,dynamic_partitions,&dyn)||!dyn)
        return bw_fail(error,"FDT carries no dynamic-partitions node");
    if(walk(t,stock_tables,&tb)||!tb.count)
        return bw_fail(error,"FDT carries no vendor partition table");
    for(i=0;i<tb.count;i++) {
        bw_zero(&d,sizeof(d));
        bw_copy(d.parent,tb.path[i],slen(tb.path[i])+1);
        if(walk(t,children,&d))return bw_fail(error,"invalid/ambiguous FDT partition tree");
        if(d.count!=15)continue;   /* the 128 MiB sibling table has 7 nodes */
        if(get(t,tb.path[i],"#address-cells",&q)||!q.found||q.size!=4||bw_be32(q.value)!=1||
           get(t,tb.path[i],"#size-cells",&q)||!q.found||q.size!=4||bw_be32(q.value)!=1)
            return bw_fail(error,"unsupported FDT partition cells");
        for(j=0;j<15;j++) {
            if(get(t,d.children[j],"label",&q)||!q.found||q.size!=slen(names[j])+1||
               !bw_equal(q.value,names[j],q.size))
                return bw_fail(error,"FDT partition order/label changed");
            if(get(t,d.children[j],"reg",&q)||!q.found||q.size!=8||
               bw_be32(q.value)!=offs[j]||bw_be32(q.value+4)!=sizes[j])
                return bw_fail(error,"FDT layout mismatch (vendor 14-partition table)");
        }
        phys++;
    }
    if(!phys)return bw_fail(error,"FDT carries no 256 MiB vendor partition table");
    return 0;
}
/* --- FIT (Flattened Image Tree) gate -------------------------------------
 * Package members may carry the vendor's native .itb container. This only
 * proves that the buffer is a structurally valid FIT with at least one image
 * holding inline data and a configuration selecting such an image. Hashes and
 * signatures are NOT verified: the stock U-Boot boots an unsigned FIT, so
 * claiming authenticity here would be false. */
#define FIT_MAX 16
#define FIT_NAME 63
struct fit {
    char image[FIT_MAX][FIT_NAME+1];
    unsigned data[FIT_MAX];
    const uint8_t *raw[FIT_MAX];
    size_t raw_len[FIT_MAX];
    unsigned char flat_dt[FIT_MAX];
    unsigned char ramdisk[FIT_MAX];
    unsigned images,configs,refs,seen_images,seen_configs,rdrefs;
    char ref[FIT_MAX][FIT_NAME+1];
    char rdref[FIT_MAX][FIT_NAME+1];
};
/* 1 = direct child, 0 = other path, -1 = name too long/embedded slash. */
static int direct_child(const char *path,const char *prefix,char *leaf,size_t cap) {
    size_t n=slen(prefix),i;
    if(slen(path)<=n||!bw_equal(path,prefix,n))return 0;
    for(i=n;path[i];i++)if(path[i]=='/')return 0;
    if(i-n>cap)return -1;
    bw_copy(leaf,path+n,i-n+1);
    return 1;
}
static int image_slot(struct fit *f,const char *name) {
    unsigned i;
    for(i=0;i<f->images;i++)if(bw_string(f->image[i],name))return (int)i;
    if(f->images==FIT_MAX)return -1;
    bw_copy(f->image[f->images],name,slen(name)+1);
    return (int)f->images++;
}
static int fit_visit(void *v,const char *path,const char *name,const uint8_t *p,size_t n) {
    struct fit *f=v;char leaf[FIT_NAME+1];int k;
    if(!name) {
        if(bw_string(path,"/images")) {if(f->seen_images++)return -1;return 0;}
        if(bw_string(path,"/configurations")) {if(f->seen_configs++)return -1;return 0;}
        k=direct_child(path,"/images/",leaf,sizeof(leaf));
        if(k<0||(k&&image_slot(f,leaf)<0))return -1;
        if(k)return 0;
        k=direct_child(path,"/configurations/",leaf,sizeof(leaf));
        if(k<0)return -1;
        if(k&&f->configs++>=FIT_MAX)return -1;
        return 0;
    }
    k=direct_child(path,"/images/",leaf,sizeof(leaf));
    if(k<0)return -1;
    if(k&&bw_string(name,"data")) {
        int i=image_slot(f,leaf);
        if(i<0||!n)return -1;
        f->data[i]=1;f->raw[i]=p;f->raw_len[i]=n;
    }
    if(k&&bw_string(name,"type")&&n>=7&&bw_equal(p,"flat_dt",7)) {
        int i=image_slot(f,leaf);
        if(i<0)return -1;
        f->flat_dt[i]=1;
    }
    if(k&&bw_string(name,"type")&&n>=8&&bw_equal(p,"ramdisk",8)) {
        int i=image_slot(f,leaf);
        if(i<0)return -1;
        f->ramdisk[i]=1;
    }
    k=direct_child(path,"/configurations/",leaf,sizeof(leaf));
    if(k<0)return -1;
    if(k&&bw_string(name,"kernel")) {
        if(f->refs==FIT_MAX||!n||n>FIT_NAME||p[n-1]||slen((const char *)p)!=n-1)return -1;
        bw_copy(f->ref[f->refs++],p,n);
    }
    if(k&&bw_string(name,"ramdisk")) {
        if(f->rdrefs==FIT_MAX||!n||n>FIT_NAME||p[n-1]||slen((const char *)p)!=n-1)return -1;
        bw_copy(f->rdref[f->rdrefs++],p,n);
    }
    return 0;
}
int bw_fit_check(const uint8_t *data,size_t length,char *error) {
    struct tree t;struct fit f;unsigned i,j;int found;
    if(open_tree(&t,data,length))return bw_fail(error,"invalid FIT header");
    bw_zero(&f,sizeof(f));
    if(walk(&t,fit_visit,&f))return bw_fail(error,"invalid FIT structure");
    if(!f.seen_images||!f.seen_configs||!f.images||!f.configs)
        return bw_fail(error,"FIT carries no images/configurations");
    if(!f.refs)return bw_fail(error,"FIT configuration selects no kernel");
    for(i=0;i<f.refs;i++) {
        found=0;
        for(j=0;j<f.images;j++)
            if(bw_string(f.image[j],f.ref[i])&&f.data[j]) {found=1;break;}
        if(!found)return bw_fail(error,"FIT kernel image is missing/empty");
    }
    return 0;
}
int bw_fit_dtb(const uint8_t *data,size_t length,const uint8_t **out,size_t *out_len,char *error) {
    struct tree t;struct fit f;unsigned i,hit=0;
    if(out)*out=0;if(out_len)*out_len=0;
    if(open_tree(&t,data,length))return bw_fail(error,"invalid FIT header");
    bw_zero(&f,sizeof(f));
    if(walk(&t,fit_visit,&f))return bw_fail(error,"invalid FIT structure");
    for(i=0;i<f.images;i++) {
        if(f.flat_dt[i]&&f.raw_len[i]) {
            if(hit++)return bw_fail(error,"FIT carries multiple flat_dt images");
            if(out)*out=f.raw[i];
            if(out_len)*out_len=f.raw_len[i];
        }
    }
    if(!hit)return bw_fail(error,"FIT carries no flat_dt image");
    return 0;
}
/* A RAM boot needs a FIT that can be handed straight to do_bootm: kernel +
 * device tree + an inline ramdisk. The kernel has to carry its own initramfs
 * because nothing is written to flash, so there is no rootfs volume to mount.
 * Structure only -- hashes/signatures are not checked, exactly like bw_fit_check. */
int bw_fit_initramfs(const uint8_t *data,size_t length,char *error) {
    struct tree t;struct fit f;unsigned i,j,found,dt=0;
    if(bw_fit_check(data,length,error))return -1;
    if(open_tree(&t,data,length))return bw_fail(error,"invalid FIT header");
    bw_zero(&f,sizeof(f));
    if(walk(&t,fit_visit,&f))return bw_fail(error,"invalid FIT structure");
    if(!f.rdrefs)return bw_fail(error,"FIT selects no ramdisk (not an initramfs)");
    for(i=0;i<f.rdrefs;i++) {
        found=0;
        for(j=0;j<f.images;j++)
            if(bw_string(f.image[j],f.rdref[i])&&f.data[j]) {found=1;break;}
        if(!found)return bw_fail(error,"FIT ramdisk image is missing/empty");
    }
    for(i=0;i<f.images;i++)if(f.flat_dt[i]&&f.raw_len[i])dt++;
    if(!dt)return bw_fail(error,"FIT carries no device tree (bootm needs one)");
    return 0;
}
int bw_fdt_layout(const uint8_t *data,size_t length,uint32_t layout,char *error) {
    /* The FDT only validates the DTB that is about to be written; it never
     * selects the layout (the vendor probe uses the run-time ubiconcat0 probe,
     * because during a first install no DTB exists at all). */
    struct tree t;
    if(layout>=BW_LAYOUT_COUNT)
        return bw_fail(error,"unsupported partition layout id");
    if(open_tree(&t,data,length))
        return bw_fail(error,"invalid/ambiguous FDT partition tree");
    if(layout==BW_LAYOUT_SG350H)return sg350h(&t,error);
    if(layout==BW_LAYOUT_SG350H_STOCK)return sg350h_stock(&t,error);
    return bw_fail(error,"unsupported partition layout id");
}
int bw_fdt_detect(const uint8_t *data,size_t length,uint32_t *layout) {
    char error[BW_ERROR_SIZE];
    if(!layout)return -1;
    if(!bw_fdt_layout(data,length,BW_LAYOUT_SG350H,error)){*layout=BW_LAYOUT_SG350H;return 0;}
    if(!bw_fdt_layout(data,length,BW_LAYOUT_SG350H_STOCK,error)){*layout=BW_LAYOUT_SG350H_STOCK;return 0;}
    return -1;
}
