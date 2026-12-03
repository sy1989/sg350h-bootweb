/* SPDX-License-Identifier: GPL-2.0-only
 * 把 live FDT 里的 "read-only" 属性名改掉，长度不变（9 字节 + NUL），
 * 这样 DTB 结构、字符串表偏移、tot_len 全都不用动。
 *
 * 用途只有一个：让 kexec 进来的那个内核看到可写的 MTD 分区
 * （ofpart_core.c 是按属性名 "read-only" 判断的）。真正的开机流程
 * 用的是 flash 里原封不动的 DTB，不受影响。
 *
 *   ./fdtpatch /sys/firmware/fdt /tmp/fdt-rw.dtb
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FDT_MAGIC 0xd00dfeedu
static const char FROM[] = "read-only";
static const char TO[] = "read-onlX";   /* 必须与 FROM 等长 */

static unsigned be32(const unsigned char *p)
{
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) |
           ((unsigned)p[2] << 8) | (unsigned)p[3];
}

int main(int argc, char **argv)
{
    FILE *f;
    unsigned char *buf;
    long n;
    unsigned total, i, hits = 0;
    size_t flen = strlen(FROM), tlen = strlen(TO);

    if (argc != 3 || flen != tlen) {
        fprintf(stderr, "usage: %s <in.dtb> <out.dtb>\n", argv[0]);
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 40) { fprintf(stderr, "too small\n"); fclose(f); return 1; }
    buf = malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "read failed\n"); fclose(f); return 1;
    }
    fclose(f);
    if (be32(buf) != FDT_MAGIC) { fprintf(stderr, "not a FDT\n"); return 1; }
    total = be32(buf + 4);
    if (total > (unsigned)n) { fprintf(stderr, "truncated FDT\n"); return 1; }

    for (i = 0; i + flen + 1 <= total; i++) {
        if (buf[i] == 'r' && !memcmp(buf + i, FROM, flen) && buf[i + flen] == 0) {
            memcpy(buf + i, TO, tlen);
            hits++;
            i += flen;
        }
    }
    f = fopen(argv[2], "wb");
    if (!f) { perror(argv[2]); return 1; }
    if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); return 1; }
    fclose(f);
    printf("fdt: %ld bytes, magic ok, tot_len=0x%x, renamed %u x \"%s\" -> \"%s\"\n",
           n, total, hits, FROM, TO);
    return hits ? 0 : 3;      /* 3 = 没找到，DTB 里本来就没有 read-only */
}
