/* SPDX-License-Identifier: GPL-2.0-only
 * SG350H kexec 诊断 init（initramfs 的 /init）。
 *
 * 运行在「忽略 DTB read-only」的诊断内核里，所以 /dev/mtd0(boot)、
 * /dev/mtd3(others) 可以直接 O_RDWR。写两段：
 *   1) others + 0x100000，0x80000：bootweb 镜像（先写，失败也还能起原系统）；
 *   2) boot  + 0x180000，0x80000：U-Boot env（CRC 由 mkenv.py 算好）。
 * 每段擦/写/回读逐字节比对；任一失败就停在这一步、不打乱顺序。
 *
 * cpio 里不带 bootweb/env 时只探测：打印 /proc/mtd、每个分区 flags、能否 O_RDWR
 * 打开，一个字节都不写。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/reboot.h>
#include <sys/types.h>
#include <sys/sysmacros.h>

#define ENV_DEV_LABEL  "boot"
#define ENV_OFF        0x180000u
#define ENV_SIZE       0x80000u
#define WEB_DEV_LABEL  "others"
#define WEB_OFF        0x100000u
#define WEB_MAX        0x80000u
#define ERASE_SIZE     0x20000u

static void msg(const char *s) { write(1, s, strlen(s)); }

static int run(char *const argv[])
{
    pid_t p = fork();
    int st = 0;
    if (p == 0) { execv(argv[0], argv); _exit(127); }
    if (p < 0) return -1;
    if (waitpid(p, &st, 0) < 0) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* /proc/mtd 里按 label 找分区号；编号不写死。 */
static int find_mtd(const char *want, int *idx_out, unsigned *size, char *dev, size_t n)
{
    FILE *f = fopen("/proc/mtd", "r");
    char line[256];
    if (!f) { perror("open /proc/mtd"); return -1; }
    while (fgets(line, sizeof(line), f)) {
        int idx; unsigned sz = 0, esz = 0; char name[64];
        if (sscanf(line, "mtd%d: %x %x \"%63[^\"]\"", &idx, &sz, &esz, name) == 4 &&
            !strcmp(name, want)) {
            snprintf(dev, n, "/dev/mtd%d", idx);
            if (idx_out) *idx_out = idx;
            if (size) *size = sz;
            printf("%s -> %s size=0x%x erasesize=0x%x\n", want, dev, sz, esz);
            fclose(f);
            return 0;
        }
    }
    fclose(f);
    return -1;
}

static void show_flags(int idx)
{
    char p[64], b[32];
    snprintf(p, sizeof(p), "/sys/class/mtd/mtd%d/flags", idx);
    int fd = open(p, O_RDONLY);
    if (fd < 0) return;
    int n = read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n > 0) { b[n] = 0; printf("mtd%d flags=%s", idx, b); }
}

static int same_file(const char *a, const char *b, unsigned len)
{
    int fa = open(a, O_RDONLY), fb = open(b, O_RDONLY);
    unsigned char x[65536], y[65536];
    unsigned left = len;
    if (fa < 0 || fb < 0) { if (fa >= 0) close(fa); if (fb >= 0) close(fb); return 0; }
    while (left) {
        size_t want = left < sizeof(x) ? left : sizeof(x);
        if (read(fa, x, want) != (ssize_t)want) { close(fa); close(fb); return 0; }
        if (read(fb, y, want) != (ssize_t)want) { close(fa); close(fb); return 0; }
        if (memcmp(x, y, want)) { close(fa); close(fb); return 0; }
        left -= (unsigned)want;
    }
    close(fa); close(fb);
    return 1;
}

/* mtdrw erase/write/read 三步 + 逐字节回读。mtdrw 自己校验对齐、打印 erasesize。 */
static int write_span(const char *dev, unsigned off, unsigned len, const char *file)
{
    char er[32], of[32], ln[32], el[32];
    snprintf(er, sizeof(er), "0x%x", off);
    snprintf(of, sizeof(of), "0x%x", off);
    snprintf(ln, sizeof(ln), "0x%x", len);
    snprintf(el, sizeof(el), "0x%x", (len + ERASE_SIZE - 1) & ~(ERASE_SIZE - 1));
    {
        char *ea[] = { "/mtdrw", "erase", (char *)dev, er, el, NULL };
        char *wa[] = { "/mtdrw", "write", (char *)dev, of, ln, (char *)file, NULL };
        char *ra[] = { "/mtdrw", "read",  (char *)dev, of, ln, "/tmp/verify.bin", NULL };
        if (run(ea)) { printf("FAIL erase %s @0x%x len=%s\n", dev, off, len ? ln : ln); return -1; }
        if (run(wa)) { printf("FAIL write %s @0x%x len=%s\n", dev, off, ln); return -1; }
        if (run(ra)) { printf("FAIL readback %s @0x%x\n", dev, off); return -1; }
    }
    if (!same_file(file, "/tmp/verify.bin", len)) {
        printf("FAIL verify %s @0x%x len=0x%x\n", dev, off, len);
        return -1;
    }
    printf("write+verify ok %s @0x%x len=0x%x\n", dev, off, len);
    return 0;
}

static unsigned file_size(const char *p)
{
    struct stat st;
    return stat(p, &st) ? 0u : (unsigned)st.st_size;
}

static int exists(const char *p) { return access(p, F_OK) == 0; }

static void finish(int rc)
{
    sync();
    if (rc) { msg("ABORT: flash untouched beyond the step printed above\n"); sleep(8); }
    else     { msg("ALL OK, rebooting\n"); sleep(2); }
    reboot(RB_AUTOBOOT);
}

int main(void)
{
    char env_dev[32], web_dev[32];
    unsigned env_sz = 0, web_sz = 0;
    int env_idx = -1, web_idx = -1, fd;

    mkdir("/proc", 0755); mkdir("/sys", 0755); mkdir("/dev", 0755);
    mkdir("/tmp", 01777);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    mount("tmpfs", "/tmp", "tmpfs", 0, NULL);
    for (fd = 0; fd < 8; fd++) {
        char p[32];
        snprintf(p, sizeof(p), "/dev/mtd%d", fd);
        if (access(p, F_OK)) mknod(p, S_IFCHR | 0600, makedev(90, fd));
    }

    msg("== sg350h kexec initramfs ==\n");
    fd = open("/proc/mtd", O_RDONLY);
    if (fd >= 0) {
        char b[2048]; int n = read(fd, b, sizeof(b) - 1);
        if (n > 0) { b[n] = 0; msg("--- /proc/mtd ---\n"); msg(b); }
        close(fd);
    }
    if (find_mtd(ENV_DEV_LABEL, &env_idx, &env_sz, env_dev, sizeof(env_dev))) {
        msg("FAIL: no 'boot' partition\n"); finish(1); return 1;
    }
    if (find_mtd(WEB_DEV_LABEL, &web_idx, &web_sz, web_dev, sizeof(web_dev))) {
        msg("FAIL: no 'others' partition\n"); finish(1); return 1;
    }
    show_flags(env_idx);
    show_flags(web_idx);

    /* read-only 生效时 mtdchar 的 open(O_RDWR) 直接 -EPERM，这是本轮最关键的一条判据。 */
    {
        int a = open(env_dev, O_RDWR), b = open(web_dev, O_RDWR);
        printf("%s O_RDWR=%s %s O_RDWR=%s\n", env_dev, a >= 0 ? "ok" : "DENIED",
               web_dev, b >= 0 ? "ok" : "DENIED");
        if (a >= 0) close(a);
        if (b >= 0) close(b);
        if (a < 0 || b < 0) { msg("FAIL: partition still read-only\n"); finish(1); return 1; }
    }
    if (env_sz < ENV_OFF + ENV_SIZE || web_sz < WEB_OFF + WEB_MAX) {
        printf("FAIL: partition smaller than expected (boot=0x%x others=0x%x)\n",
               env_sz, web_sz);
        finish(1); return 1;
    }

    /* 写什么由 cpio 里带了什么决定，不再用 /do-write 开关：
     *   两个都没带 -> 只探测，一个字节不写；
     *   只带 bootweb -> 先只放页面，bootcmd 不动，这一轮就算失败板子照样起原系统；
     *   只带 env    -> 页面已验证过，再改 bootcmd；
     *   两个都带    -> 一次做完（顺序 bootweb 在前，见下）。
     * 分两轮的意义：没有串口时，env 是唯一会让板子起不来的写操作，让它单独一轮。 */
    {
        int have_web = exists("/bootweb.img"), have_env = exists("/env.bin");

        if (!have_web && !have_env) {
            msg("PROBE OK: writable mtd, nothing to write\n");
            finish(0); return 0;
        }

        {
            unsigned wl = have_web ? file_size("/bootweb.img") : 0;
            unsigned el = have_env ? file_size("/env.bin") : 0;
            printf("bootweb=%u%s env=%u%s\n", wl, have_web ? "" : "(skip)",
                   el, have_env ? "" : "(skip)");
            if (have_web && wl != WEB_MAX) {
                msg("FAIL: bootweb.img must be 0x80000\n"); finish(1); return 1;
            }
            if (have_env && el != ENV_SIZE) {
                msg("FAIL: env.bin must be 0x80000\n"); finish(1); return 1;
            }
            /* 顺序有意为之：bootweb 先落盘，env 最后。env 写坏时 bootcmd 还是 zxboot，
             * 原厂系统照常启动，只是页面没了；反过来会两头落空。 */
            if (have_web && write_span(web_dev, WEB_OFF, wl, "/bootweb.img")) {
                finish(1); return 1;
            }
            if (have_env && write_span(env_dev, ENV_OFF, el, "/env.bin")) {
                finish(1); return 1;
            }
        }
    }
    finish(0);
    return 0;
}
