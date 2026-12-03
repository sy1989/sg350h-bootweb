/* SPDX-License-Identifier: GPL-2.0-only */
/* Raw single-partition restore for the SG350H layouts. The uploaded image is
 * one partition backup; the MODE decides how file bytes map onto flash:
 *
 *   padbad  (backup tool pads each bad block in place, file is exactly
 *            partition-sized):  file block i -> partition offset + i*ES.
 *   skipbad (backup tool skips bad blocks, file is compacted and smaller):
 *            file block k -> k-th GOOD block of the partition.
 *   oob     (backup tool dumped the spare area too, `nanddump --oob`):
 *            (page+64|128) bytes per page for every page of the partition.
 *            Only the spare's first byte is used -- the factory bad-block
 *            marker -- and the data is written through the normal page path,
 *            so the driver still computes ECC and marks bad blocks itself.
 *
 * The size table is authoritative; a manually chosen mode must still match its
 * own expected size, so a mismatch can never silently reinterpret the image.
 * A compacted OOB dump is refused: its bad blocks were dropped, so their
 * offsets cannot be recovered. */
#include "internal.h"
static int same(const char *a,const char *b) {
    while(*a&&*b) {if(*a!=*b)return 0;a++;b++;}
    return *a==*b;
}
int bw_restore_validate(const void *v,size_t n,uint32_t layout,const char *partition,
                        uint32_t mode,struct bw_result *out,char error[BW_ERROR_SIZE]) {
    const struct bw_layout_info *li;const struct bw_partition *parts,*part=0;
    unsigned count,i,j,size_t_name=0,oob=0;size_t size;
    if(!error)return -1;error[0]=0;
    if(!v||!out||!partition)return bw_fail(error,"invalid restore request");
    if(mode>BW_RESTORE_OOB)return bw_fail(error,"unknown restore mode");
    li=bw_layout_info(layout);
    parts=bw_partitions(layout,&count);
    if(!li||!parts)return bw_fail(error,"raw partition restore requires an SG350H layout");
    for(i=0;i<count;i++)if(same(parts[i].name,partition)) {part=&parts[i];break;}
    if(!part)return bw_fail(error,"unknown partition name");
    for(j=0;part->name[j];j++) {}
    if(j>=sizeof(out->writes[0].name))return bw_fail(error,"partition name overflow");
    size_t_name=j;
    bw_zero(out,sizeof(*out));
    size=part->size;
    if(n<BW_ERASE_SIZE)return bw_fail(error,"image smaller than one erase block");
    /* A whole-partition OOB dump is exactly (page+64|128) bytes per page. */
    {uint32_t pages=(uint32_t)(size/BW_PAGE_SIZE);
     if(n==(size_t)pages*(BW_PAGE_SIZE+0x40))oob=0x40;
     else if(n==(size_t)pages*(BW_PAGE_SIZE+0x80))oob=0x80;}
    if(n>size&&!oob)
        return bw_fail(error,"image is larger than the partition but is not a whole-partition OOB dump (page+OOB per page)");
    if(mode==BW_RESTORE_AUTO)
        /* Equal size -> padbad. When a partition has no bad blocks both
         * encodings are byte-identical, so padbad is always the safe pick. */
        mode=n==size?BW_RESTORE_PADBAD:oob?BW_RESTORE_OOB:BW_RESTORE_SKIPBAD;
    if(mode==BW_RESTORE_OOB&&!oob)
        return bw_fail(error,"OOB restore needs an image with (page+OOB) bytes for every page of the partition");
    if(mode==BW_RESTORE_PADBAD&&n!=size)
        return bw_fail(error,"padbad restore requires an image exactly partition-sized");
    if(mode==BW_RESTORE_SKIPBAD&&n%BW_ERASE_SIZE)
        return bw_fail(error,"skipbad restore requires a block-aligned image size");
    if(mode==BW_RESTORE_SKIPBAD&&(part->flags&BW_PART_RAW_ADDR))
        return bw_fail(error,"partition is read at fixed offsets; a compacted restore would move the content (padbad required)");
    out->kind=BW_SYSTEM;out->layout=layout;out->count=1;
    out->package_bytes=n;out->restore_mode=mode;out->restore_oob=oob;
    bw_sha256(v,n,out->package_sha256);
    {struct bw_span *s=&out->writes[0];
     bw_copy(s->name,part->name,size_t_name+1);
     s->offset=part->offset;s->capacity=part->size;
     s->data_offset=0;s->length=n;
     bw_copy(s->sha256,out->package_sha256,65);}
    return 0;
}
