/*
 * mtdblkwrite - 通过 /dev/mtdblockN 写只读 MTD 分区（DTB 里带 read-only 的那种）
 *
 * 原理：read-only 属性只让 mtdchar 的 O_RDWR 打开失败（mtdchar_open 检查
 * MTD_WRITEABLE），而 mtdblock 的 erase_write() 直接调 mtd_erase()/mtd_write()，
 * 不看这个标志位。所以从块设备侧可以整块擦写。
 *
 * 每个动作都自带校验：写之前先确认目标是空白，写之后从 /dev/mtdN（只读通道）
 * 回读逐字节比较，不一致就报错退出，绝不"写完就算成功"。
 *
 * 用法（块大小默认 131072，即本机 erasesize）：
 *   mtdblkwrite blank <mtdN> <offset> <len> [bs]
 *       只读检查：offset..offset+len 是否全为 0xFF（不写任何东西）
 *   mtdblkwrite probe <mtdblockN> <mtdN> <offset> [bs]
 *       零变化探针：把这一块原样读出、原样写回、回读比较。
 *       只允许在全 0xFF 的块上做（-f 可强制），用来验证 mtdblock 写路径通不通。
 *   mtdblkwrite write <mtdblockN> <mtdN> <offset> <file> [bs]
 *       把 file 写进去（file 大小必须是 bs 的整数倍），然后回读校验。
 *
 * 退出码：0 成功，1 失败，2 用法错误，3 目标非空白（未写入）。
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *prog = "mtdblkwrite";
static int force = 0;

static void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stdout, fmt, ap);
	va_end(ap);
	fflush(stdout);
}

static void die(const char *what)
{
	fprintf(stderr, "%s: %s: %s\n", prog, what, strerror(errno));
	exit(1);
}

static void usage(void)
{
	fprintf(stderr,
		"usage: %s [-f] blank <mtdN> <offset> <len> [bs]\n"
		"       %s [-f] probe <mtdblockN> <mtdN> <offset> [bs]\n"
		"       %s [-f] write <mtdblockN> <mtdN> <offset> <file> [bs]\n",
		prog, prog, prog);
	exit(2);
}

static unsigned long long parse(const char *s)
{
	char *end = NULL;
	unsigned long long v = strtoull(s, &end, 0);
	if (!end || *end) {
		fprintf(stderr, "%s: bad number '%s'\n", prog, s);
		exit(2);
	}
	return v;
}

static int read_full(int fd, unsigned long long off, void *buf, size_t len)
{
	size_t got = 0;
	while (got < len) {
		ssize_t n = pread(fd, (char *)buf + got, len - got,
				  (off_t)(off + got));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		got += (size_t)n;
	}
	return 0;
}

static int write_full(int fd, unsigned long long off, const void *buf, size_t len)
{
	size_t put = 0;
	while (put < len) {
		ssize_t n = pwrite(fd, (const char *)buf + put, len - put,
				   (off_t)(off + put));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		put += (size_t)n;
	}
	return 0;
}

static int all_ff(const unsigned char *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (b[i] != 0xff)
			return 0;
	return 1;
}

static unsigned long long first_non_ff(const unsigned char *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (b[i] != 0xff)
			return i;
	return n;
}

static unsigned long long first_diff(const unsigned char *a,
				     const unsigned char *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (a[i] != b[i])
			return i;
	return n;
}

static unsigned long long device_size(int fd)
{
	off_t e = lseek(fd, 0, SEEK_END);
	if (e < 0)
		die("lseek");
	return (unsigned long long)e;
}

static void check_range(int fd, unsigned long long off, unsigned long long len)
{
	unsigned long long size = device_size(fd);
	if (len == 0 || off + len > size) {
		fprintf(stderr, "%s: range 0x%llx+0x%llx outside device (0x%llx)\n",
			prog, off, len, size);
		exit(2);
	}
}

/* 由 /dev/mtdN（只读通道）回读并与期望内容逐字节比较 */
static int verify(int romtd, unsigned long long off, const unsigned char *want,
		  size_t len, const char *label)
{
	unsigned char *got = malloc(len);
	if (!got)
		die("malloc");
	if (read_full(romtd, off, got, len) < 0) {
		fprintf(stderr, "%s: verify readback failed: %s\n", prog,
			strerror(errno));
		free(got);
		return -1;
	}
	unsigned long long d = first_diff(want, got, len);
	if (d != len) {
		fprintf(stderr, "%s: %s MISMATCH at 0x%llx (want %02x got %02x)\n",
			prog, label, off + d, want[d], got[d]);
		free(got);
		return -1;
	}
	free(got);
	say("  %s: readback identical (%zu bytes)\n", label, len);
	return 0;
}

static int do_blank(const char *romtd_s, unsigned long long off,
		    unsigned long long len, size_t bs)
{
	int romtd = open(romtd_s, O_RDONLY);
	if (romtd < 0)
		die(romtd_s);
	check_range(romtd, off, len);

	unsigned char *buf = malloc(bs);
	if (!buf)
		die("malloc");

	int rc = 0;
	for (unsigned long long o = off; o < off + len; o += bs) {
		size_t n = (off + len - o < bs) ? (size_t)(off + len - o) : bs;
		if (read_full(romtd, o, buf, n) < 0) {
			fprintf(stderr, "%s: read 0x%llx failed: %s\n", prog, o,
				strerror(errno));
			rc = 1;
			break;
		}
		if (!all_ff(buf, n)) {
			unsigned long long d = first_non_ff(buf, n);
			say("  block 0x%llx: NOT blank (first non-FF at 0x%llx)\n",
			    o, o + d);
			rc = 3;
			break;
		}
		say("  block 0x%llx: 0xFF x %zu\n", o, n);
	}
	close(romtd);
	free(buf);
	return rc;
}

static int do_write(const char *blk_s, const char *romtd_s,
		    unsigned long long off, const char *file, size_t bs)
{
	int romtd = open(romtd_s, O_RDONLY);
	if (romtd < 0)
		die(romtd_s);
	check_range(romtd, off, bs);

	int f = open(file, O_RDONLY);
	if (f < 0)
		die(file);
	off_t fsz = lseek(f, 0, SEEK_END);
	if (fsz <= 0 || (unsigned long long)fsz % bs) {
		fprintf(stderr, "%s: %s size %lld is not a multiple of %zu\n",
			prog, file, (long long)fsz, bs);
		return 2;
	}
	size_t len = (size_t)fsz;
	check_range(romtd, off, len);

	unsigned char *data = malloc(len);
	unsigned char *orig = malloc(len);
	if (!data || !orig)
		die("malloc");
	if (read_full(f, 0, data, len) < 0)
		die("read input file");
	close(f);

	/* 目标区必须本来就空白，否则拒绝（除非 -f） */
	if (read_full(romtd, off, orig, len) < 0)
		die("read target");
	if (!all_ff(orig, len) && !force) {
		unsigned long long d = first_non_ff(orig, len);
		fprintf(stderr,
			"%s: target 0x%llx..0x%llx is NOT blank (first non-FF at "
			"0x%llx), refuse to erase\n",
			prog, off, off + len, off + d);
		free(data);
		free(orig);
		close(romtd);
		return 3;
	}
	if (!all_ff(orig, len))
		say("  warning: target not blank, forced\n");

	int blk = open(blk_s, O_RDWR);
	if (blk < 0)
		die(blk_s);

	say("write %zu bytes (%.1f KiB, %zu blocks) to %s @ 0x%llx\n", len,
	    len / 1024.0, len / bs, blk_s, off);

	size_t done = 0;
	while (done < len) {
		if (write_full(blk, off + done, data + done, bs) < 0) {
			fprintf(stderr, "%s: pwrite at 0x%llx failed: %s\n", prog,
				off + done, strerror(errno));
			close(blk);
			free(data);
			free(orig);
			close(romtd);
			return 1;
		}
		done += bs;
		say("  block 0x%llx: written\n", off + done - bs);
	}

	/* 让 mtdblock 把缓存刷到 flash：fsync + close（release 时还会刷一次） */
	if (fsync(blk) < 0)
		die("fsync");
	close(blk);
	sync();

	int rc = verify(romtd, off, data, len, "write");

	free(data);
	free(orig);
	close(romtd);
	if (rc == 0)
		say("OK\n");
	return rc == 0 ? 0 : 1;
}

static int do_probe(const char *blk_s, const char *romtd_s,
		    unsigned long long off, size_t bs)
{
	int romtd = open(romtd_s, O_RDONLY);
	if (romtd < 0)
		die(romtd_s);
	check_range(romtd, off, bs);

	unsigned char *buf = malloc(bs);
	unsigned char *got = malloc(bs);
	if (!buf || !got)
		die("malloc");
	if (read_full(romtd, off, buf, bs) < 0)
		die("read block");

	int blank = all_ff(buf, bs);
	if (!blank && !force) {
		unsigned long long d = first_non_ff(buf, bs);
		fprintf(stderr,
			"%s: block 0x%llx is NOT blank (first non-FF at 0x%llx), "
			"refuse to touch it\n",
			prog, off, off + d);
		free(buf);
		free(got);
		close(romtd);
		return 3;
	}
	say("probe: block 0x%llx (%zu bytes, %s), erase+rewrite identical\n",
	    off, bs, blank ? "blank" : "non-blank, forced");

	int blk = open(blk_s, O_RDWR);
	if (blk < 0)
		die(blk_s);
	if (write_full(blk, off, buf, bs) < 0) {
		fprintf(stderr, "%s: pwrite failed: %s\n", prog, strerror(errno));
		close(blk);
		free(buf);
		free(got);
		close(romtd);
		return 1;
	}
	say("  written back\n");
	if (fsync(blk) < 0)
		die("fsync");
	close(blk);
	sync();

	if (read_full(romtd, off, got, bs) < 0)
		die("readback");
	unsigned long long d = first_diff(buf, got, bs);
	if (d != bs) {
		fprintf(stderr, "%s: MISMATCH at 0x%llx (want %02x got %02x)\n",
			prog, off + d, buf[d], got[d]);
		free(buf);
		free(got);
		close(romtd);
		return 1;
	}
	say("  readback identical -> mtdblock write path WORKS\n");

	free(buf);
	free(got);
	close(romtd);
	return 0;
}

int main(int argc, char **argv)
{
	int i = 1;
	if (i < argc && strcmp(argv[i], "-f") == 0) {
		force = 1;
		i++;
	}
	if (argc - i < 2)
		usage();
	const char *mode = argv[i++];
	size_t bs = 131072;

	if (strcmp(mode, "blank") == 0) {
		if (argc - i < 3)
			usage();
		const char *romtd = argv[i++];
		unsigned long long off = parse(argv[i++]);
		unsigned long long len = parse(argv[i++]);
		if (argc - i >= 1)
			bs = (size_t)parse(argv[i++]);
		return do_blank(romtd, off, len, bs);
	}
	if (strcmp(mode, "probe") == 0) {
		if (argc - i < 3)
			usage();
		const char *blk = argv[i++];
		const char *romtd = argv[i++];
		unsigned long long off = parse(argv[i++]);
		if (argc - i >= 1)
			bs = (size_t)parse(argv[i++]);
		return do_probe(blk, romtd, off, bs);
	}
	if (strcmp(mode, "write") == 0) {
		if (argc - i < 4)
			usage();
		const char *blk = argv[i++];
		const char *romtd = argv[i++];
		unsigned long long off = parse(argv[i++]);
		const char *file = argv[i++];
		if (argc - i >= 1)
			bs = (size_t)parse(argv[i++]);
		return do_write(blk, romtd, off, file, bs);
	}
	usage();
	return 2;
}
