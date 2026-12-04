/* SPDX-License-Identifier: GPL-2.0-only
 * 直接问内核：legacy kexec_load / kexec_file_load 是真实现，还是 ENOSYS 空桩。
 *
 * 为什么光看 kallsyms 不行：arm64 的 COND_SYSCALL 宏（arch/arm64/include/asm/
 * syscall_wrapper.h）把空桩编成一个独立函数
 *
 *     asmlinkage long __weak __arm64_sys_kexec_load(const struct pt_regs *regs)
 *     { return sys_ni_syscall(); }
 *
 * 所以「符号在」和「地址跟 sys_ni_syscall 不同」两件事都证明不了什么 —— 真实现
 * 和空桩的符号名、地址形态完全一样，只能真调一次看返回值。
 *
 *   kexec_load(0, 0, NULL, 0)      真实现：0（卸载一个不存在的镜像，无副作用）
 *                                  空桩：  -1 / ENOSYS(38)
 *   kexec_file_load(-1,-1,0,NULL,0) 真实现：-EINVAL 或 -EBADF
 *                                  空桩：  -1 / ENOSYS(38)
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>

#ifndef __NR_kexec_load
#define __NR_kexec_load 104          /* arm64, asm-generic */
#endif
#ifndef __NR_kexec_file_load
#define __NR_kexec_file_load 294     /* arm64, asm-generic */
#endif

static void one(const char *name, long nr)
{
    long r;

    errno = 0;
    if (nr == __NR_kexec_load) {
        /* nr_segments = 0 -> 只做一次 xchg(dest_image, NULL)，不碰任何内存。 */
        r = syscall(nr, 0ul, 0ul, (void *)0, 0ul);
    } else {
        r = syscall(nr, -1, -1, 0ul, (void *)0, 0ul);
    }

    if (r < 0) {
        if (errno == ENOSYS)
            printf("%-16s -> ENOSYS  (空桩，内核没编这个 syscall)\n", name);
        else
            printf("%-16s -> -1 errno=%d (%s)  => 实现在，参数被拒\n",
                   name, errno, strerror(errno));
    } else {
        printf("%-16s -> %ld  => 实现在\n", name, r);
    }
}

int main(void)
{
    printf("arm64 syscall probe (pid %d)\n", (int)getpid());
    one("kexec_load", __NR_kexec_load);
    one("kexec_file_load", __NR_kexec_file_load);
    return 0;
}
