// SPDX-License-Identifier: GPL-2.0-only
//! mtdtool — 裸 MTD 诊断 / 写入工具（aarch64 musl 静态，零依赖）
//!
//! 为什么不用 nandwrite：
//!   mtd-utils 在 -o / -O 模式下用 writesize(2048) 做输入对齐检查，
//!   而 oob 模式的页尺寸是 writesize + oobsize(2112)，2112 % 2048 != 0，
//!   于是任何带 OOB 的写入都被拒（"Input file is not page-aligned"）。
//!   本工具直接发 MEMWRITEOOB64 / MEMREADOOB64，绕开那段检查。
//!
//! 编译（PC 侧，无需交叉工具链）：
//!   rustc -O --target aarch64-unknown-linux-musl \
//!         -C panic=abort -C strip=symbols mtdtool.rs -o mtdtool

use std::env;
use std::fs::{self, File, OpenOptions};
use std::io;
use std::os::unix::fs::FileExt;
use std::os::unix::io::AsRawFd;
use std::process::exit;

const SYS_IOCTL: u64 = 29; // arm64: __NR_ioctl

const MTDFILEMODE: u64 = 0x0000_4D13; // _IO('M', 19)
const MEMGETINFO: u64 = 0x8020_4D01; // _IOR('M', 1, struct mtd_info_user)
const MEMERASE64: u64 = 0x4010_4D14; // _IOW('M', 20, struct erase_info_user64)
const MEMWRITEOOB64: u64 = 0xC018_4D15; // _IOWR('M', 21, struct mtd_oob_buf64)
const MEMREADOOB64: u64 = 0xC018_4D16; // _IOWR('M', 22, struct mtd_oob_buf64)
const MEMGETBADBLOCK: u64 = 0x4008_4D0B; // _IOW('M', 11, loff_t)

const MTD_FILE_MODE_NORMAL: i32 = 0;
const MTD_FILE_MODE_RAW: i32 = 1;

#[repr(C)]
#[derive(Default, Clone, Copy)]
struct MtdInfo {
    mtype: u8,
    flags: u32,
    size: u32,
    erasesize: u32,
    writesize: u32,
    oobsize: u32,
    padding: u64,
}

#[repr(C)]
struct EraseInfo64 {
    start: u64,
    length: u64,
}

#[repr(C)]
struct OobBuf64 {
    start: u64,
    pad: u32,
    len: u32,
    ptr: u64,
}

#[inline]
unsafe fn sys_ioctl(fd: i64, req: u64, arg: u64) -> i64 {
    let ret: i64;
    core::arch::asm!(
        "svc 0",
        in("x8") SYS_IOCTL,
        inlateout("x0") fd => ret,
        in("x1") req,
        in("x2") arg,
        options(nostack)
    );
    ret
}

fn ioctl(fd: i32, req: u64, arg: *mut u8, what: &str) -> io::Result<()> {
    let r = unsafe { sys_ioctl(fd as i64, req, arg as u64) };
    if r < 0 {
        let e = io::Error::from_raw_os_error((-r) as i32);
        Err(io::Error::new(e.kind(), format!("{what}: {e}")))
    } else {
        Ok(())
    }
}

fn die(msg: &str) -> ! {
    eprintln!("mtdtool: {msg}");
    exit(1);
}

fn num(s: &str) -> u64 {
    let t = s.trim();
    let r = match t.strip_prefix("0x").or_else(|| t.strip_prefix("0X")) {
        Some(h) => u64::from_str_radix(h, 16),
        None => t.parse::<u64>(),
    };
    r.unwrap_or_else(|_| die(&format!("bad number: {s}")))
}

fn open_dev(path: &str) -> File {
    OpenOptions::new()
        .read(true)
        .write(true)
        .open(path)
        .unwrap_or_else(|e| die(&format!("open {path}: {e}")))
}

fn get_info(f: &File) -> MtdInfo {
    let mut inf = MtdInfo::default();
    ioctl(
        f.as_raw_fd(),
        MEMGETINFO,
        &mut inf as *mut MtdInfo as *mut u8,
        "MEMGETINFO",
    )
    .unwrap_or_else(|e| die(&e.to_string()));
    inf
}

fn set_mode(f: &File, mode: i32) {
    // MTDFILEMODE 的参数是模式值本身，不是指针（mtdchar_change_mode(mtdc, arg)）
    let r = unsafe { sys_ioctl(f.as_raw_fd() as i64, MTDFILEMODE, mode as u64) };
    if r < 0 {
        let e = io::Error::from_raw_os_error((-r) as i32);
        die(&format!("MTDFILEMODE {mode}: {e}"));
    }
}

fn hexdump(buf: &[u8], base: u64) {
    for (i, chunk) in buf.chunks(16).enumerate() {
        print!("{:08x}  ", base + (i * 16) as u64);
        for j in 0..16 {
            match chunk.get(j) {
                Some(b) => print!("{b:02x} "),
                None => print!("   "),
            }
            if j == 7 {
                print!(" ");
            }
        }
        print!(" |");
        for b in chunk {
            let c = *b;
            print!("{}", if (0x20..0x7f).contains(&c) { c as char } else { '.' });
        }
        println!("|");
    }
}

fn cmd_info(path: &str) {
    let f = open_dev(path);
    let i = get_info(&f);
    println!("mtd       {path}");
    println!("type      {}", i.mtype);
    println!("flags     0x{:08x}", i.flags);
    println!("size      0x{:x} ({} B, {} MiB)", i.size, i.size, i.size >> 20);
    println!("erasesize 0x{:x} ({} KiB)", i.erasesize, i.erasesize >> 10);
    println!("writesize 0x{:x} ({} B)", i.writesize, i.writesize);
    println!("oobsize   {} B", i.oobsize);
    if i.erasesize > 0 {
        println!("blocks    {}", i.size / i.erasesize);
    }
    if i.writesize > 0 {
        println!("pages/blk {}", i.erasesize / i.writesize);
    }
}

fn cmd_bad(path: &str, off: u64) {
    let f = open_dev(path);
    let i = get_info(&f);
    if off % i.erasesize as u64 != 0 {
        die("offset must be eraseblock aligned");
    }
    let mut o = off;
    let r = unsafe { sys_ioctl(f.as_raw_fd() as i64, MEMGETBADBLOCK, &mut o as *mut u64 as u64) };
    if r < 0 {
        die(&format!(
            "MEMGETBADBLOCK: {}",
            io::Error::from_raw_os_error((-r) as i32)
        ));
    }
    println!(
        "block @0x{off:x}: {}",
        if r == 0 { "good" } else { "BAD" }
    );
}

fn cmd_erase(path: &str, off: u64, len: u64) {
    let f = open_dev(path);
    let i = get_info(&f);
    let es = i.erasesize as u64;
    if es == 0 || off % es != 0 || len % es != 0 || len == 0 {
        die(&format!("offset/length must be non-zero multiples of 0x{es:x}"));
    }
    if off + len > i.size as u64 {
        die("range exceeds device");
    }
    let mut ei = EraseInfo64 {
        start: off,
        length: len,
    };
    ioctl(
        f.as_raw_fd(),
        MEMERASE64,
        &mut ei as *mut EraseInfo64 as *mut u8,
        &format!("MEMERASE64 @0x{off:x}+0x{len:x}"),
    )
    .unwrap_or_else(|e| die(&e.to_string()));
    println!("erased 0x{len:x} B at 0x{off:x} ({} blocks)", len / es);
}

fn cmd_roob(path: &str, off: u64, len: Option<u64>) {
    let f = open_dev(path);
    let i = get_info(&f);
    let n = len.unwrap_or(i.oobsize as u64) as usize;
    if n == 0 || n > i.oobsize as usize {
        die(&format!("len must be 1..={}", i.oobsize));
    }
    if off % i.writesize as u64 != 0 {
        die(&format!("offset must be page aligned (0x{:x})", i.writesize));
    }
    let mut buf = vec![0u8; n];
    let mut ob = OobBuf64 {
        start: off,
        pad: 0,
        len: n as u32,
        ptr: buf.as_mut_ptr() as u64,
    };
    ioctl(
        f.as_raw_fd(),
        MEMREADOOB64,
        &mut ob as *mut OobBuf64 as *mut u8,
        "MEMREADOOB64",
    )
    .unwrap_or_else(|e| die(&e.to_string()));
    hexdump(&buf, off);
}

fn cmd_woob(path: &str, off: u64, file: &str) {
    let f = open_dev(path);
    let i = get_info(&f);
    let mut buf = fs::read(file).unwrap_or_else(|e| die(&format!("read {file}: {e}")));
    if buf.len() != i.oobsize as usize {
        die(&format!(
            "oob file must be exactly {} bytes, got {}",
            i.oobsize,
            buf.len()
        ));
    }
    if off % i.writesize as u64 != 0 {
        die(&format!("offset must be page aligned (0x{:x})", i.writesize));
    }
    let mut ob = OobBuf64 {
        start: off,
        pad: 0,
        len: buf.len() as u32,
        ptr: buf.as_mut_ptr() as u64,
    };
    ioctl(
        f.as_raw_fd(),
        MEMWRITEOOB64,
        &mut ob as *mut OobBuf64 as *mut u8,
        "MEMWRITEOOB64",
    )
    .unwrap_or_else(|e| die(&e.to_string()));
    println!("wrote {} B oob at 0x{off:x}", buf.len());
}

fn cmd_rawread(path: &str, off: u64, len: u64, out: Option<&str>) {
    let f = open_dev(path);
    let i = get_info(&f);
    set_mode(&f, MTD_FILE_MODE_RAW);
    let mut buf = vec![0u8; len as usize];
    let mut done = 0usize;
    while done < buf.len() {
        let n = f
            .read_at(&mut buf[done..], off + done as u64)
            .unwrap_or_else(|e| die(&format!("read_at: {e}")));
        if n == 0 {
            break;
        }
        done += n;
    }
    match out {
        Some(p) => {
            fs::write(p, &buf[..done]).unwrap_or_else(|e| die(&format!("write {p}: {e}")));
            println!("{done} B -> {p}");
        }
        None => hexdump(&buf[..done.min(4096)], off),
    }
    let _ = i;
}

fn cmd_rawwrite(path: &str, off: u64, file: &str) {
    let f = open_dev(path);
    let i = get_info(&f);
    let buf = fs::read(file).unwrap_or_else(|e| die(&format!("read {file}: {e}")));
    if buf.len() % i.writesize as usize != 0 {
        die(&format!(
            "data must be a multiple of writesize {} (got {})",
            i.writesize,
            buf.len()
        ));
    }
    if off % i.writesize as u64 != 0 {
        die("offset must be page aligned");
    }
    set_mode(&f, MTD_FILE_MODE_RAW);
    let mut done = 0usize;
    while done < buf.len() {
        let n = f
            .write_at(&buf[done..], off + done as u64)
            .unwrap_or_else(|e| die(&format!("write_at: {e}")));
        if n == 0 {
            break;
        }
        done += n;
    }
    println!("raw wrote {done} B at 0x{off:x} ({} pages)", done / i.writesize as usize);
}

fn cmd_normal(path: &str) {
    let f = open_dev(path);
    set_mode(&f, MTD_FILE_MODE_NORMAL);
    println!("{path}: MTD_FILE_MODE_NORMAL");
}

fn usage() -> ! {
    eprintln!(
        "\
mtdtool — bare MTD tool (aarch64 musl)

  mtdtool info   <dev>
  mtdtool bad    <dev> <block-off>
  mtdtool erase  <dev> <off> <len>
  mtdtool roob   <dev> <page-off> [len]
  mtdtool woob   <dev> <page-off> <file>      (file = oobsize bytes)
  mtdtool rawread  <dev> <off> <len> [outfile]
  mtdtool rawwrite <dev> <off> <file>
  mtdtool normal <dev>

offsets accept 0x hex or decimal."
    );
    exit(2)
}

fn main() {
    let a: Vec<String> = env::args().collect();
    if a.len() < 2 {
        usage();
    }
    match a[1].as_str() {
        "info" => {
            let d = a.get(2).unwrap_or_else(|| usage());
            cmd_info(d);
        }
        "bad" => {
            let d = a.get(2).unwrap_or_else(|| usage());
            let o = a.get(3).unwrap_or_else(|| usage());
            cmd_bad(d, num(o));
        }
        "erase" => {
            let d = a.get(2).unwrap_or_else(|| usage());
            let o = a.get(3).unwrap_or_else(|| usage());
            let l = a.get(4).unwrap_or_else(|| usage());
            cmd_erase(d, num(o), num(l));
        }
        "roob" => {
            let d = a.get(2).unwrap_or_else(|| usage());
            let o = a.get(3).unwrap_or_else(|| usage());
            cmd_roob(d, num(o), a.get(4).map(|s| num(s)));
        }
        "woob" => {
            let d = a.get(2).unwrap_or_else(|| usage());
            let o = a.get(3).unwrap_or_else(|| usage());
            let f = a.get(4).unwrap_or_else(|| usage());
            cmd_woob(d, num(o), f);
        }
        "rawread" => {
            let d = a.get(2).unwrap_or_else(|| usage());
            let o = a.get(3).unwrap_or_else(|| usage());
            let l = a.get(4).unwrap_or_else(|| usage());
            cmd_rawread(d, num(o), num(l), a.get(5).map(|s| s.as_str()));
        }
        "rawwrite" => {
            let d = a.get(2).unwrap_or_else(|| usage());
            let o = a.get(3).unwrap_or_else(|| usage());
            let f = a.get(4).unwrap_or_else(|| usage());
            cmd_rawwrite(d, num(o), f);
        }
        "normal" => {
            let d = a.get(2).unwrap_or_else(|| usage());
            cmd_normal(d);
        }
        "-h" | "--help" | "help" => usage(),
        other => {
            eprintln!("mtdtool: unknown command {other}");
            usage();
        }
    }
}
