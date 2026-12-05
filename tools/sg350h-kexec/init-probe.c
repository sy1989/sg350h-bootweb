/* SPDX-License-Identifier: GPL-2.0-only
 * SG350H kexec 交接诊断探针（initramfs 的 /init）。
 *
 * 目的：没有串口时，判断 kexec 到底把内核换过去了没有。
 *
 * 判据链（三重保险，保证板子一定回来）：
 *   1) 打开 /dev/watchdog，设 20s 超时，保持 fd 不喂 —— 就算 reboot 和 sysrq
 *      都失败，20 秒后硬件狗也会把板子复位；
 *   2) 往 others +0x200000 写一个带阶段字符串的 128KB 块（避开 bootweb 的
 *      +0x100000），回读逐字节比对；
 *   3) 先 reboot(RB_AUTOBOOT)，返回了再 echo b > /proc/sysrq-trigger。
 *
 * 原系统起来后这样读：
 *   dd if=/dev/mtd3 bs=1 skip=$((0x200000)) count=512 2>/dev/null | strings
 *
 *   - 看到 "SG350H-KEXEC-ALIVE"  -> 内核起来了、init 跑了、mtd 可写
 *   - 什么都没有                 -> 内核没起来，或 initramfs 没解包
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/types.h>
#include <sys/sysmacros.h>

#ifndef MEMERASE
struct erase_info_user { unsigned int start; unsigned int length; };
#define MEMERASE _IOW('M', 2, struct erase_info_user)
#endif
#ifndef WDIOC_SETTIMEOUT
#define WDIOC_SETTIMEOUT _IOWR('W', 6, int)
#define WDIOC_KEEPALIVE  _IOR('W', 5, int)
#endif

#define MARK_LABEL  "others"
#define MARK_OFF    0x200000u
#define MARK_LEN    0x20000u        /* 一个 128KB 擦除块 */
#define WD_TIMEOUT  20

static void msg(const char *s) { write(1, s, strlen(s)); }
static void say(const char *a, const char *b)
{
    write(1, a, strlen(a));
    if (b) write(1, b, strlen(b));
    write(1, "\n", 1);
}

/* /proc/mtd 按 label 找分区号，不写死编号。 */
static int find_mtd(const char *want, int *idx_out, unsigned *size)
{
    FILE *f = fopen("/proc/mtd", "r");
    char line[256];
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        int idx; unsigned sz = 0, esz = 0; char name[64];
        if (sscanf(line, "mtd%d: %x %x \"%63[^\"]\"", &idx, &sz, &esz, name) == 4 &&
            !strcmp(name, want)) {
            if (idx_out) *idx_out = idx;
            if (size) *size = sz;
            fclose(f);
            return 0;
        }
    }
    fclose(f);
    return -1;
}

static void read_flags(int idx, char *out, size_t n)
{
    char p[64]; int fd;
    snprintf(p, sizeof(p), "/sys/class/mtd/mtd%d/flags", idx);
    out[0] = 0;
    fd = open(p, O_RDONLY);
    if (fd < 0) { snprintf(out, n, "?"); return; }
    int r = read(fd, out, n - 1);
    close(fd);
    if (r > 0) { out[r] = 0; char *nl = strchr(out, '\n'); if (nl) *nl = 0; }
    else snprintf(out, n, "?");
}

static int dump_mtd(void)
{
    int fd = open("/proc/mtd", O_RDONLY);
    char b[2048]; int n;
    if (fd < 0) return -1;
    n = read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n > 0) { b[n] = 0; msg("--- /proc/mtd ---\n"); msg(b); }
    return 0;
}

/* 读一个小文本文件到 out，去掉换行；失败填空。 */
static void slurp(const char *path, char *out, size_t n, int strip_nl)
{
    int fd = open(path, O_RDONLY);
    int r;
    out[0] = 0;
    if (fd < 0) { snprintf(out, n, "?"); return; }
    r = read(fd, out, n - 1);
    close(fd);
    if (r <= 0) { snprintf(out, n, "?"); return; }
    out[r] = 0;
    if (strip_nl) { char *p = strpbrk(out, "\r\n"); if (p) *p = 0; }
}

/* 写标记块：erase -> write -> readback 比对。返回 0 成功。
 * 头部除了阶段/标志，还带 uptime 和内核版本 —— 这是判断「新内核真的起来了」
 * 而不是「原系统又启动了一遍」的硬证据。 */
static int write_mark(int idx, const char *stage, const char *flags)
{
    char dev[32], hdr[768], up[32], ver[160], cmd[320];
    int fd, len, rc = -1;
    unsigned char *buf = malloc(MARK_LEN);
    struct erase_info_user ei;

    if (!buf) return -1;
    memset(buf, 0xFF, MARK_LEN);
    slurp("/proc/uptime", up, sizeof(up), 1);
    slurp("/proc/version", ver, sizeof(ver), 1);
    slurp("/proc/cmdline", cmd, sizeof(cmd), 1);
    len = snprintf(hdr, sizeof(hdr),
                   "SG350H-KEXEC-ALIVE\n"
                   "stage=%s\n"
                   "flags=0x%s\n"
                   "mtd=%d\n"
                   "uptime=%s\n"
                   "version=%s\n"
                   "cmdline=%s\n"
                   "---\n",
                   stage, flags, idx, up, ver, cmd);
    if (len > 0 && (size_t)len < MARK_LEN) memcpy(buf, hdr, (size_t)len);

    snprintf(dev, sizeof(dev), "/dev/mtd%d", idx);
    fd = open(dev, O_RDWR);
    if (fd < 0) { say("open O_RDWR failed: ", strerror(errno)); free(buf); return -1; }

    ei.start = MARK_OFF; ei.length = MARK_LEN;
    if (ioctl(fd, MEMERASE, &ei) < 0) {
        say("MEMERASE failed: ", strerror(errno));
        goto out;
    }
    if (lseek(fd, (off_t)MARK_OFF, SEEK_SET) < 0) {
        say("lseek failed: ", strerror(errno));
        goto out;
    }
    {
        ssize_t w = write(fd, buf, MARK_LEN);
        if (w != (ssize_t)MARK_LEN) {
            char e[64]; snprintf(e, sizeof(e), "write %zd/%u: %s",
                                 w, MARK_LEN, strerror(errno));
            say("", e);
            goto out;
        }
    }
    fsync(fd);
    close(fd);
    fd = -1;

    /* 回读比对 */
    {
        unsigned char *rb = malloc(MARK_LEN);
        int rfd = open(dev, O_RDONLY);
        if (!rb || rfd < 0) { free(rb); if (rfd >= 0) close(rfd); goto out; }
        if (lseek(rfd, (off_t)MARK_OFF, SEEK_SET) < 0 ||
            read(rfd, rb, MARK_LEN) != (ssize_t)MARK_LEN) {
            say("readback failed: ", strerror(errno));
            close(rfd); free(rb); goto out;
        }
        close(rfd);
        if (memcmp(rb, buf, MARK_LEN)) {
            unsigned i = 0;
            while (i < MARK_LEN && rb[i] == buf[i]) i++;
            { char e[80]; snprintf(e, sizeof(e), "verify mismatch at +0x%x", i);
              say("", e); }
            free(rb); goto out;
        }
        free(rb);
    }
    rc = 0;
out:
    if (fd >= 0) close(fd);
    free(buf);
    return rc;
}

static int arm_watchdog(void)
{
    int fd = open("/dev/watchdog", O_WRONLY);
    int t = WD_TIMEOUT;
    if (fd < 0) { say("watchdog unavailable: ", strerror(errno)); return -1; }
    if (ioctl(fd, WDIOC_SETTIMEOUT, &t) < 0)
        say("WDIOC_SETTIMEOUT failed: ", strerror(errno));
    else {
        char b[48]; snprintf(b, sizeof(b), "watchdog armed at %ds (not feeding)", t);
        say("", b);
    }
    /* 故意不 close、不 KEEPALIVE —— 让它在超时后复位。 */
    return fd;
}

static void hard_reset(void)
{
    int fd;
    sync();
    msg("reboot(RB_AUTOBOOT) ...\n");
    reboot(RB_AUTOBOOT);
    /* 走到这里说明 reboot 返回了 */
    msg("reboot returned, trying sysrq-trigger\n");
    fd = open("/proc/sysrq-trigger", O_WRONLY);
    if (fd >= 0) { write(fd, "b", 1); close(fd); }
    msg("sysrq returned, waiting for watchdog\n");
    for (;;) pause();
}

int main(void)
{
    int idx = -1, fd;
    unsigned size = 0;
    char flags[32];

    mkdir("/proc", 0755); mkdir("/sys", 0755); mkdir("/dev", 0755);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    for (fd = 0; fd < 8; fd++) {
        char p[32];
        snprintf(p, sizeof(p), "/dev/mtd%d", fd);
        if (access(p, F_OK)) mknod(p, S_IFCHR | 0600, makedev(90, fd));
    }

    msg("\n== sg350h kexec probe init ==\n");

    /* 先上保险：看门狗一旦设好，就算后面全挂也会复位。 */
    arm_watchdog();

    dump_mtd();
    if (find_mtd(MARK_LABEL, &idx, &size)) {
        msg("FAIL: no 'others' partition\n");
        hard_reset();
    }
    read_flags(idx, flags, sizeof(flags));
    {
        char b[96];
        snprintf(b, sizeof(b), "others -> /dev/mtd%d size=0x%x flags=0x%s",
                 idx, size, flags);
        say("", b);
    }
    if (size < MARK_OFF + MARK_LEN) {
        msg("FAIL: others too small\n");
        hard_reset();
    }

    if (write_mark(idx, "init-alive", flags) == 0)
        msg("MARK WRITTEN OK\n");
    else
        msg("MARK WRITE FAILED (mtd may still be read-only)\n");

    msg("probe done, rebooting\n");
    sleep(2);
    hard_reset();
    return 0;
}
