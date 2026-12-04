/* SPDX-License-Identifier: GPL-2.0-only */
#include "internal.h"
/* The table a restore was posted against: an explicit override when the page
 * asked for the other SG350H table, otherwise whatever the device runs. */
static uint32_t restore_layout(const struct bw_task *t) {
    return t->restore_layout?t->restore_layout:t->layout;
}
int bw_task_init(struct bw_task *t,void *buffer,size_t cap,const char *base,uint32_t layout,const char *token) {
    uint32_t chip_oob;
    if(!t||!buffer||cap<1536||cap>BW_MAX_UPLOAD||!bw_hex64(base)||!bw_hex64(token)||
       layout>=BW_LAYOUT_COUNT)return -1;
    /* The spare size belongs to the device, not to the task: keep it across a
     * cross-target re-init so a later OOB restore is still checked against
     * THIS chip instead of falling back to the 64/128 probe. */
    chip_oob=t->chip_oob;
    bw_zero(t,sizeof(*t));t->buffer=buffer;t->capacity=cap;t->layout=layout;
    t->chip_oob=chip_oob;
    bw_copy(t->base,base,65);bw_copy(t->token,token,65);return 0;
}
int bw_task_begin(struct bw_task *t,size_t n,uint64_t id) {
    if(t->state!=BW_IDLE||!id)return bw_fail(t->error,"another task exists; explicit cancel required");
    if(n<1536||n>t->capacity)return bw_fail(t->error,"invalid upload length");
    t->id=id;t->expected=n;t->received=0;t->state=BW_RECEIVING;t->error[0]=0;return 0;
}
int bw_task_feed(struct bw_task *t,const void *p,size_t n) {
    if(t->state!=BW_RECEIVING)return bw_fail(t->error,"no receiving task");
    if(n>t->expected-t->received) {t->state=BW_FAILED;return bw_fail(t->error,"upload exceeds Content-Length");}
    bw_copy(t->buffer+t->received,p,n);t->received+=n;return 0;
}
int bw_task_finish(struct bw_task *t) {
    const struct bw_layout_info *li;
    if(t->state!=BW_RECEIVING)return bw_fail(t->error,"upload is not receiving");
    if(t->received!=t->expected) {t->state=BW_FAILED;return bw_fail(t->error,"truncated upload; nothing erased");}
    t->state=BW_VALIDATING;
    li=bw_layout_info(t->layout);
    /* The entry gate already classified the installed base and the page shows
     * any warning; upload validation only checks the package and layout. */
    if(!li) {t->state=BW_FAILED;return bw_fail(t->error,"unsupported partition layout id");}
    if(t->restore) {
        /* Raw single-partition restore (SG350H): size-table mode dispatch.
         * restore_layout is the table the page picked (0 = the running one).
         * A whole-flash range has no partition name; its absolute address is
         * checked against the same protection policy by the range validator. */
        if(t->restore_range) {
            if(bw_restore_validate_range(t->buffer,t->received,restore_layout(t),
                                         t->restore_offset,t->restore_mode,
                                         (int)t->restore_pad_tail,t->chip_oob,
                                         &t->result,t->error)) {t->state=BW_FAILED;return -1;}
        } else if(bw_restore_validate(t->buffer,t->received,restore_layout(t),t->partition,
                               t->restore_mode,t->restore_offset,(int)t->restore_chunked,
                               (int)t->restore_pad_tail,t->chip_oob,
                               &t->result,t->error)) {t->state=BW_FAILED;return -1;}
        t->state=BW_READY;return 0;
    }
    if(bw_validate_runtime(t->buffer,t->received,t->layout,&t->result,t->error)) {t->state=BW_FAILED;return -1;}
    t->state=BW_READY;return 0;
}
int bw_task_confirm(struct bw_task *t,uint64_t id,const char *hash,const char *token) {
    if(!bw_hex64(token)||!bw_equal(t->token,token,65)||!bw_hex64(hash)||id!=t->id||
       !bw_equal(hash,t->result.package_sha256,65))return bw_fail(t->error,"wrong task/token/package digest");
    if(t->state==BW_QUEUED||t->state==BW_WRITING||t->state==BW_SUCCESS)return 0;
    if(t->state!=BW_READY)return bw_fail(t->error,"task is not validated and ready");
    t->state=BW_QUEUED;return 0;
}
int bw_task_cancel(struct bw_task *t,const char *token) {
    if(!bw_hex64(token)||!bw_equal(t->token,token,65))return bw_fail(t->error,"invalid token");
    if(t->state==BW_QUEUED||t->state==BW_WRITING||t->state==BW_SUCCESS)
        return bw_fail(t->error,"cannot clear a queued/writing/successful task (reboot required)");
    t->state=BW_IDLE;t->received=0;t->expected=0;t->id=0;t->error[0]=0;
    t->restore=0;t->restore_mode=0;t->restore_offset=0;t->restore_chunked=0;
    t->restore_pad_tail=0;t->restore_layout=0;t->restore_range=0;
    t->partition[0]=0;
    bw_zero(&t->result,sizeof(t->result));return 0;
}
int bw_task_release(struct bw_task *t) {
    if(!t||!t->restore)return bw_fail(t->error,"only a restore task can be released");
    if(t->state!=BW_SUCCESS&&t->state!=BW_FAILED)
        return bw_fail(t->error,"restore task is not finished");
    t->state=BW_IDLE;t->id=0;t->expected=t->received=0;
    t->restore=0;t->restore_mode=0;t->restore_offset=0;t->restore_chunked=0;
    t->restore_pad_tail=0;t->restore_layout=0;t->restore_range=0;
    t->partition[0]=0;bw_zero(&t->result,sizeof(t->result));return 0;
}
int bw_task_run(struct bw_task *t,const struct bw_port *p,void *work,size_t n) {
    char digest[65];
    if(t->state!=BW_QUEUED)return bw_fail(t->error,"no queued task (never replay completed flash)");
    t->state=BW_WRITING;
    bw_sha256(t->buffer,t->received,digest);
    if(!bw_equal(digest,t->result.package_sha256,65)) {t->state=BW_FAILED;return bw_fail(t->error,"frozen upload changed after confirmation");}
    /* A raw squashfs root is converted to UBI PEB by PEB while writing, so the
     * upload buffer only holds the package and no UBI work area is needed. */
    if(t->restore) {
        if(bw_restore_execute(t->buffer,t->received,restore_layout(t),&t->result,p,work,n,t->error)) {t->state=BW_FAILED;return -1;}
        t->state=BW_SUCCESS;return 0;
    }
    if(bw_execute_ex(t->buffer,t->received,t->base,t->layout,t->install_flags,p,
                     work,n,0,0,t->error)) {t->state=BW_FAILED;return -1;}
    t->state=BW_SUCCESS;return 0;
}
