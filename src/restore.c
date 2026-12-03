/* SPDX-License-Identifier: GPL-2.0-only */
/* Raw single-partition restore for the SG350H layouts. The uploaded image is
 * one partition backup (or one slice of a whole-flash dump); the MODE decides
 * how file bytes map onto flash:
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
 * offsets cannot be recovered.
 *
 * A whole-flash dump is cut in the browser (no 256 MiB upload into a 24 MiB
 * buffer) and posted partition by partition, then chunk by chunk. Such a slice
 * names its byte offset inside the partition: chunked=1 relaxes padbad/oob to a
 * block-aligned sub-range and refuses skipbad, whose compaction depends on the
 * whole image. Offsets stay relative to the partition, so the executor can
 * write exactly [offset, offset+span) and nothing else. */
#include "internal.h"
static int same(const char *a,const char *b) {
    while(*a&&*b) {if(*a!=*b)return 0;a++;b++;}
    return *a==*b;
}
int bw_restore_validate(const void *v,size_t n,uint32_t layout,const char *partition,
                        uint32_t mode,uint32_t offset,int chunked,
                        struct bw_result *out,char error[BW_ERROR_SIZE]) {
    const struct bw_layout_info *li;const struct bw_partition *parts,*part=0;
    unsigned count,i,j,size_t_name=0,oob=0;
    size_t size,span=0,pages=0;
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
    if(offset%BW_ERASE_SIZE||offset>=size)
        return bw_fail(error,"restore offset must be erase-block aligned and inside the partition");
    if(chunked&&mode==BW_RESTORE_SKIPBAD)
        return bw_fail(error,"a compacted dump cannot be split: skipbad needs the whole partition");
    if(!chunked) {
        /* Whole-image rules: exactly the partition, a compacted smaller image,
         * or a page-aligned OOB dump of the whole partition. */
        {uint32_t whole=(uint32_t)(size/BW_PAGE_SIZE);
         if(n==(size_t)whole*(BW_PAGE_SIZE+0x40))oob=0x40;
         else if(n==(size_t)whole*(BW_PAGE_SIZE+0x80))oob=0x80;}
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
        span=size;
    } else {
        /* Chunk of a whole-flash dump. It must start and end on erase-block
         * boundaries: the executor erases whole blocks and the page never cuts
         * mid-block. A spare of 64 bytes is tried first -- it is what this
         * board's SPI-NAND carries -- and only an explicit padbad request skips
         * the OOB probe entirely, so a block-aligned padbad slice can never be
         * reinterpreted with a page stride. */
        if(mode!=BW_RESTORE_PADBAD) {
            if(n%(BW_PAGE_SIZE+0x40)==0) {
                pages=n/(BW_PAGE_SIZE+0x40);
                if(pages%64==0&&pages*BW_PAGE_SIZE<=size-offset)oob=0x40;
            }
            if(!oob&&n%(BW_PAGE_SIZE+0x80)==0) {
                size_t p=n/(BW_PAGE_SIZE+0x80);
                if(p%64==0&&p*BW_PAGE_SIZE<=size-offset) {pages=p;oob=0x80;}
            }
            if(oob)pages=n/(BW_PAGE_SIZE+oob);
        }
        if(mode==BW_RESTORE_AUTO)mode=oob?BW_RESTORE_OOB:BW_RESTORE_PADBAD;
        if(mode==BW_RESTORE_OOB) {
            if(!oob)
                return bw_fail(error,"OOB slice must hold whole erase blocks of (page+64|128) bytes and fit the partition");
            span=pages*BW_PAGE_SIZE;
        } else {
            if(n%BW_ERASE_SIZE)
                return bw_fail(error,"a padbad slice must be erase-block sized");
            if(n>size-offset)
                return bw_fail(error,"slice runs past the end of the partition");
            span=n;
        }
    }
    if(!span)return bw_fail(error,"restore covers no whole erase block");
    out->kind=BW_SYSTEM;out->layout=layout;out->count=1;
    out->package_bytes=n;out->restore_mode=mode;out->restore_oob=oob;
    out->restore_offset=offset;
    bw_sha256(v,n,out->package_sha256);
    {struct bw_span *s=&out->writes[0];
     bw_copy(s->name,part->name,size_t_name+1);
     s->offset=part->offset;s->capacity=part->size;
     s->data_offset=0;s->length=n;
     bw_copy(s->sha256,out->package_sha256,65);}
    return 0;
}
