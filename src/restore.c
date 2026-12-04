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
 *            (page+spare) bytes per page for every page of the partition.
 *            The spare size belongs to the chip in the socket (64 B parallel
 *            NAND, 128 B SPI-NAND) and is passed in as chip_oob.
 *            Only the two leading spare bytes are used -- the factory
 *            bad-block marker on this controller -- and the data is written
 *            through the normal page path, so the driver still computes ECC
 *            and marks bad blocks itself. The marker is a hint, not the truth:
 *            `nanddump --bb=padbad` fills bad blocks (spare included) with
 *            0xFF, so a dump taken that way carries no roster at all and the
 *            chip's own table is what protects those blocks.
 *
 * The size table is authoritative; a manually chosen mode must still match its
 * own expected size, so a mismatch can never silently reinterpret the image.
 * A compacted OOB dump is refused: its bad blocks were dropped, so their
 * offsets cannot be recovered.
 *
 * An image that ends part-way into an erase block is accepted only with
 * pad_tail: the tail block is erased and the file bytes are programmed, so the
 * remainder reads back 0xFF (the pad is free, not an extra write). Without
 * pad_tail such a file is refused -- a firmware blob (0x6ea800) wants the pad,
 * a dump truncated mid-block must not be written with its tail zeroed.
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
                        uint32_t mode,uint32_t offset,int chunked,int pad_tail,
                        uint32_t chip_oob,struct bw_result *out,char error[BW_ERROR_SIZE]) {
    const struct bw_layout_info *li;const struct bw_partition *parts,*part=0;
    unsigned count,i,j,size_t_name=0,oob=0,c,nc=0;
    uint32_t cand[2];
    size_t size,span=0,pages=0,pad=0;
    if(!error)return -1;error[0]=0;
    if(!v||!out||!partition)return bw_fail(error,"invalid restore request");
    if(mode>BW_RESTORE_OOB)return bw_fail(error,"unknown restore mode");
    /* The spare size is a property of the part in the socket. 64 B is
     * parallel NAND, 128 B SPI-NAND; a dump made on the other carrier keeps
     * the same data pages only by accident and would shift every page of a
     * slice, so it is refused instead of guessed. A build without runtime
     * geometry (host tests) still probes both. */
    if(chip_oob>BW_PAGE_SIZE)return bw_fail(error,"implausible NAND spare size");
    if(chip_oob)cand[nc++]=chip_oob;
    else {cand[nc++]=0x40;cand[nc++]=0x80;}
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
        {size_t whole=size/BW_PAGE_SIZE;
         for(c=0;c<nc;c++)
             if(n==(size_t)whole*(BW_PAGE_SIZE+cand[c])) {oob=cand[c];break;}}
        if(n>size&&!oob)
            return bw_fail(error,"image is larger than the partition but is not a whole-partition OOB dump for this chip's spare size");
        /* A raw firmware image is often not a whole number of erase blocks
         * (the kernel FIT from the field log, 0x6ea800, is page-aligned and
         * 96 KiB short of a block). NAND erases 128 KiB at a time, so the tail
         * block is erased and only the image bytes are programmed; the rest of
         * that block stays erased and reads back 0xFF -- "pad with 0xFF" is
         * free, not a second write pass. That is right for a firmware blob but
         * WRONG to infer for an unknown file: a dump truncated mid-block would
         * get its last block quietly zeroed. So padding is opt-in (pad_tail)
         * and the page asks the user before posting such a file. */
        if(!oob&&n%BW_ERASE_SIZE) {
            if(!pad_tail)
                return bw_fail(error,"image is not erase-block aligned (128 KiB): it ends part-way into a block; enable 0xFF padding to write it anyway");
            pad=BW_ERASE_SIZE-n%BW_ERASE_SIZE;
            if(n+pad>size)
                return bw_fail(error,"image plus 0xFF padding is larger than the partition");
        }
        if(mode==BW_RESTORE_AUTO)
            /* Equal size -> padbad. When a partition has no bad blocks both
             * encodings are byte-identical, so padbad is always the safe pick. */
            mode=n+pad==size?BW_RESTORE_PADBAD:oob?BW_RESTORE_OOB:BW_RESTORE_SKIPBAD;
        if(mode==BW_RESTORE_OOB&&!oob)
            return bw_fail(error,"OOB restore needs an image with (page+spare) bytes for every page, using this NAND chip's spare size");
        if(mode==BW_RESTORE_PADBAD&&n+pad!=size)
            return bw_fail(error,"padbad restore requires an image exactly partition-sized");
        if(mode==BW_RESTORE_SKIPBAD&&(part->flags&BW_PART_RAW_ADDR))
            return bw_fail(error,"partition is read at fixed offsets; a compacted restore would move the content (padbad required)");
        span=size;
    } else {
        /* Chunk of a whole-flash dump. It must start and end on erase-block
         * boundaries: the executor erases whole blocks and the page never cuts
         * mid-block. padbad is not probed at all, so a block-aligned slice can
         * never be reinterpreted with a page stride by accident. */
        if(mode!=BW_RESTORE_PADBAD) {
            for(c=0;c<nc;c++) {
                size_t stride=BW_PAGE_SIZE+cand[c],p;
                if(n%stride)continue;
                p=n/stride;
                if(p%64==0&&p*BW_PAGE_SIZE<=size-offset) {pages=p;oob=cand[c];break;}
            }
        }
        if(mode==BW_RESTORE_AUTO)mode=oob?BW_RESTORE_OOB:BW_RESTORE_PADBAD;
        if(mode==BW_RESTORE_OOB) {
            if(!oob)
                return bw_fail(error,"OOB slice must hold whole erase blocks of (page+spare) bytes for this chip and fit the partition");
            span=pages*BW_PAGE_SIZE;
        } else {
            /* A padbad slice is one block run of a whole-flash dump, so it is
             * block-sized by construction. The one exception is the last slice
             * of a file that stops part-way into a block: pad_tail lets that
             * single block be padded, never past the partition end. */
            if(n%BW_ERASE_SIZE) {
                if(!pad_tail)
                    return bw_fail(error,"a padbad slice must be erase-block sized (this one ends part-way into a block; enable 0xFF padding)");
                pad=BW_ERASE_SIZE-n%BW_ERASE_SIZE;
            }
            if(n+pad>size-offset)
                return bw_fail(error,"slice runs past the end of the partition");
            span=n+pad;
        }
    }
    if(!span)return bw_fail(error,"restore covers no whole erase block");
    out->kind=BW_SYSTEM;out->layout=layout;out->count=1;
    out->package_bytes=n;out->restore_mode=mode;out->restore_oob=oob;
    out->restore_offset=offset;out->restore_pad=(uint32_t)pad;
    bw_sha256(v,n,out->package_sha256);
    {struct bw_span *s=&out->writes[0];
     bw_copy(s->name,part->name,size_t_name+1);
     s->offset=part->offset;s->capacity=part->size;
     s->data_offset=0;s->length=n;
     bw_copy(s->sha256,out->package_sha256,65);}
    return 0;
}

/* Whole-flash range: the upload names an absolute flash address, not a
 * partition. It may cross partition boundaries -- that is the point, one
 * contiguous request instead of one per partition. The same policy gate as a
 * partition restore applies: block aligned, inside flash, and no overlap with
 * the protected boot/env window (bw_span_writable). A compacted dump is
 * refused: without a partition roster its blocks cannot be re-placed at
 * absolute offsets. */
int bw_restore_validate_range(const void *v,size_t n,uint32_t layout,
                              uint32_t address,uint32_t mode,int pad_tail,
                              uint32_t chip_oob,struct bw_result *out,
                              char error[BW_ERROR_SIZE]) {
    uint32_t cand[2];unsigned c,nc=0,oob=0;size_t span=0,pad=0;
    if(!error)return -1;error[0]=0;
    if(!v||!out)return bw_fail(error,"invalid restore request");
    if(!bw_layout_info(layout))return bw_fail(error,"range restore requires an SG350H layout");
    if(mode!=BW_RESTORE_PADBAD&&mode!=BW_RESTORE_OOB)
        return bw_fail(error,"a whole-flash range supports only padbad and oob (skipbad has no absolute offsets)");
    if(chip_oob>BW_PAGE_SIZE)return bw_fail(error,"implausible NAND spare size");
    if(chip_oob)cand[nc++]=chip_oob;
    else {cand[nc++]=0x40;cand[nc++]=0x80;}
    if(address%BW_ERASE_SIZE||address>=BW_FLASH_SIZE)
        return bw_fail(error,"range address must be erase-block aligned and inside flash");
    if(mode==BW_RESTORE_OOB) {
        for(c=0;c<nc;c++) {
            size_t stride=BW_PAGE_SIZE+cand[c];
            size_t wire=(size_t)(BW_ERASE_SIZE/BW_PAGE_SIZE)*stride;
            if(n%wire)continue;
            oob=cand[c];span=n/wire*BW_ERASE_SIZE;break;
        }
        if(!oob)return bw_fail(error,"OOB range must hold whole erase blocks of (page+spare) bytes for this chip");
    } else {
        if(n%BW_ERASE_SIZE) {
            if(!pad_tail)
                return bw_fail(error,"range image is not erase-block aligned (128 KiB); enable 0xFF padding to write it anyway");
            pad=BW_ERASE_SIZE-n%BW_ERASE_SIZE;
        }
        span=n+pad;
    }
    if(!span)return bw_fail(error,"restore covers no whole erase block");
    if((uint64_t)address+span>BW_FLASH_SIZE)
        return bw_fail(error,"restore range runs past the end of flash");
    if(!bw_span_writable(layout,address,(uint32_t)span))
        return bw_fail(error,"restore range touches a protected or overflowing block");
    bw_zero(out,sizeof(*out));
    out->kind=BW_SYSTEM;out->layout=layout;out->count=1;
    out->package_bytes=n;out->restore_mode=mode;out->restore_oob=oob;
    out->restore_offset=address;out->restore_pad=(uint32_t)pad;
    out->restore_range=1;
    bw_sha256(v,n,out->package_sha256);
    {struct bw_span *s=&out->writes[0];
     bw_copy(s->name,"whole",6);
     s->offset=address;s->capacity=(uint32_t)span;
     s->data_offset=0;s->length=n;
     bw_copy(s->sha256,out->package_sha256,65);}
    return 0;
}
