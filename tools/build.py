#!/usr/bin/env python3
"""Build the exact C validator for the host, plus the device AArch64 ELF.

Use a local Zig 0.14.1 path; nothing is installed system-wide or downloaded.
The separate synthetic test DLL can NEVER be linked into the AArch64 output.
"""
import argparse
import hashlib
from pathlib import Path
import subprocess
import sys
import time

import page

ROOT = Path(__file__).resolve().parents[1]
SOURCES = [ROOT / "src" / (name + ".c") for name in
           ("hash", "json", "fdt", "layout", "package", "restore", "ubi", "flash", "env", "task", "http", "entry_gate")]
# The rebuilt bootweb lives in its own partition @0x200000 and is only ever
# booted by the V13 layer2 bootcmd, so the release RAM/write attach verifies
# against the V13 stage2 fingerprint (0x20000..0x180000 of uboot-layer2.bin,
# identical to BW_BASE_V13; the V11-era measurement 16e789a3… is retired with
# the old 0x1e0000 bootweb tail). Used by the device build;
# test builds override with -DBW_TEST_BASE*/-DBW_TEST_BASE_V13.
INSTALLED_STAGE2 = "0909b96af91909eda0b005cc7bf89712bb60ff9dc38ecb1b0af9b9d801ed6ab7"


def lwip_sources(path):
    core = [path / ("core/" + x + ".c") for x in
            ("init", "def", "inet_chksum", "ip", "mem", "memp", "netif", "pbuf",
             "stats", "sys", "tcp", "tcp_in", "tcp_out", "timeouts")]
    return (core + [path / ("core/ipv4/" + x + ".c") for x in ("etharp", "icmp", "ip4", "ip4_addr")]
            + [path / "netif/ethernet.c", ROOT / "adapter/lwip/bridge.c"])


def main():
    default_zig = (ROOT / ".build/toolchain/zig-x86_64-windows-0.14.1/zig.exe"
                   if sys.platform == "win32"
                   else ROOT / ".build/toolchain/zig-x86_64-linux-0.14.1/zig")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zig", type=Path, default=default_zig)
    parser.add_argument("--host-only", action="store_true")
    parser.add_argument("--test-core", action="store_true", help="also build isolated synthetic-NAND test DLL")
    parser.add_argument("--test-net", action="store_true", help="also build the in-memory Ethernet/TCP test DLL")
    parser.add_argument("--test-service", action="store_true", help="also build the isolated native HTTP service test DLL")
    parser.add_argument("--ubsan", action="store_true", help="trap undefined behavior in HOST libraries only")
    parser.add_argument("--lwip-dir", type=Path, default=ROOT / ".build/deps/lwip-2.2.0/src",
                        help="pinned BSD lwIP source tree only; no foreign board drivers are used")
    parser.add_argument("--unadapted", action="store_true",
                        help="build the validation-only native ELF instead of the device image: "
                             "the unverified adapter answers -1 to every call, so the output is "
                             "not flashable. Only the offline verification report wants it")
    parser.add_argument("--sg350h-base", metavar="SHA256", default="",
                        help="expected SHA256 of the SG350H read-only 0x0..0x20000 BTL block. "
                             "Empty keeps the value measured on the reference unit")
    # SG350H is the only board in this tree, so the switch is kept only so old
    # commands keep working.
    parser.add_argument("--sg350h", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--allow-uboot-write", nargs="?", const="all",
                        choices=("code", "all"), default=None, metavar="{code,all}",
                        help="SG350H only: lift the default lock on the vendor boot region "
                             "0x0..0x180000 (BW_UBOOT_WRITE_MODE). 'code' = 1 opens "
                             "0x20000..0x180000 and keeps the BTL erase block 0x0..0x20000 "
                             "protected, so a bad write is still TTL-recoverable; 'all' (or the "
                             "bare flag) = 2 opens the whole region. The default build is locked "
                             "(mode 0) and is the only flavour built without this flag")
    parser.add_argument("--ip", default="192.168.1.2", metavar="A.B.C.D",
                        help="recovery service IPv4 (default 192.168.1.2). Deliberately outside "
                             "the vendor U-Boot subnet so a laptop can keep both addresses")
    parser.add_argument("--port", type=int, default=80,
                        help="recovery service TCP port (default 80)")
    parser.add_argument("--window-ms", type=int, default=10000, metavar="MS",
                        help="the single boot-time entry window (default 10000): inside it either "
                             "GET /recover or holding Reset for BW_RESET_HOLD_MS (3 s, fixed) "
                             "starts the service; once started it stays until reboot. No entry by "
                             "the deadline means a normal boot. 0 disables the automatic window "
                             "so only `bootm 0x93000000 serve` starts the service")
    parser.add_argument("--link-wait-ms", type=int, default=30000, metavar="MS",
                        help="extra time the entry window may wait for the lan1 PHY to finish "
                             "negotiating before its deadline is allowed to expire (default "
                             "30000, 0 = fixed deadline). The window itself is unchanged: this "
                             "only covers the case where no frame can arrive yet, so a reboot "
                             "out of Linux is not a race against a dead link")
    parser.add_argument("--vendor-debug", action="store_true",
                        help="print the vendor attach trace on the console (ethstate/ethinit rc/"
                             "rxhook slot/poll rc); BW_VENDOR_DEBUG=1. Diagnostics only")
    parser.add_argument("--copper-wait-ms", type=int, default=20000, metavar="MS",
                        help="SG350H only: how long entry waits for lan1's copper link to come up "
                             "before running the vendor port init (default 20000). This runs BEFORE "
                             "the entry window is armed, so it delays bootweb but never shortens "
                             "the time available to press Reset or open the page")
    parser.add_argument("--probe-only", action="store_true",
                        help="SG350H only: entry reads the lan1 PHY registers and the reset/gate "
                             "state through raw MDIO and prints them, touching NOTHING; the PHY "
                             "revive is compiled out. A cold boot and a warm reboot then differ "
                             "only by what Linux left behind, which is the measurement, not a "
                             "guess. BW_SG350H_PROBE_ONLY=1")
    parser.add_argument("--reset-only", action="store_true",
                        help="SG350H only: build a network-silent image. After the read-only "
                             "probe the network is NOT initialized: eth_init/GPY211C revive/lwIP/"
                             "RX hook are skipped on a normal boot. A Reset hold for "
                             "BW_RESET_HOLD_MS inside the window starts the network and service; "
                             "no hold hands lan1 to the kernel exactly as U-Boot left it. The "
                             "`bootm 0x93000000 serve` console override still forces service. "
                             "Output name gets a -resetonly suffix. BW_RESET_ONLY=1")
    args = parser.parse_args()
    if args.allow_uboot_write and args.unadapted:
        parser.error("--allow-uboot-write needs the device build: --unadapted has no attach, "
                     "so an unlocked region would be dead code")
    uboot_mode = 0 if not args.allow_uboot_write else (1 if args.allow_uboot_write == "code" else 2)
    zig = args.zig.resolve()
    if not zig.is_file():
        parser.error("provide --zig; no compiler was found")
    parts = args.ip.split(".")
    if len(parts) != 4 or any(not p.isdigit() or int(p) > 255 for p in parts):
        parser.error("--ip must be a dotted quad such as 192.168.1.2")
    if not 0 < args.port < 65536:
        parser.error("--port must be 1..65535")
    if args.window_ms < 0:
        parser.error("--window-ms must be 0 or more (0 disables the automatic entry window)")
    if args.link_wait_ms < 0:
        parser.error("--link-wait-ms must be 0 or more (0 keeps the deadline fixed)")
    if args.copper_wait_ms < 0:
        parser.error("--copper-wait-ms must be 0 or more (0 skips the copper-link wait)")
    ipv4 = 0
    for part in parts:
        ipv4 = (ipv4 << 8) | int(part)
    # The address, port and the ONE entry window are single defines: the lwIP
    # netif, the listener and the gate all read them, so a build cannot
    # half-move. The 3 s Reset hold is a fixed constant, not another knob.
    # The version is generated, never hand-edited: two images flashed on the
    # same day must be tellable apart from the page alone, which is exactly the
    # question "is this the build with the fix or the one before it".
    def _git(*args):
        try:
            done = subprocess.run(["git", "-C", str(ROOT), *args],
                                  capture_output=True, text=True, check=False)
        except OSError:
            return ""
        return done.stdout.strip() if done.returncode == 0 else ""
    build_version = "%s-%s%s" % (time.strftime("%Y.%m.%d"),
                                 _git("rev-parse", "--short", "HEAD") or "nogit",
                                 "-dirty" if _git("status", "--porcelain") else "")
    net_flags = ["-DBW_IPV4=%uu" % ipv4, "-DBW_PORT=%du" % args.port,
                 "-DBW_BOOT_WINDOW_MS=%du" % args.window_ms,
                 "-DBW_LINK_WAIT_MS=%du" % args.link_wait_ms,
                 "-DBW_COPPER_WAIT_MS=%du" % args.copper_wait_ms,
                 '-DBW_VERSION="' + build_version + '"']
    if args.probe_only:
        net_flags.append("-DBW_SG350H_PROBE_ONLY=1u")
    print("bootweb version: " + build_version)
    print("bootweb window: %d ms (Reset hold: BW_RESET_HOLD_MS = 3 s, fixed)" % args.window_ms)
    print("bootweb link wait: %d ms extra while no frame can arrive (0 = fixed deadline)"
          % args.link_wait_ms)
    print("bootweb copper wait: %d ms at entry for lan1's PHY link (0 = no wait)"
          % args.copper_wait_ms)
    if args.probe_only:
        print("bootweb entry: PROBE ONLY -- lan1 PHY/reset registers are printed, nothing is touched")
    if args.reset_only:
        print("bootweb entry: RESET ONLY -- network is silent until a Reset hold; "
              "no hold leaves lan1 untouched for the kernel")
    build = ROOT / ".build"
    build.mkdir(exist_ok=True)
    flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-builtin",
             *net_flags,
             "-I" + str(ROOT / "include"), "-I" + str(ROOT / "src"), "-I" + str(build)]
    suffix = ".dll" if sys.platform == "win32" else ".so"
    fake = hashlib.sha256(b"B" * 0x160000).hexdigest()
    fake_sg350h = hashlib.sha256(b"D" * 0x20000).hexdigest()
    # The SG350H default fingerprint is measured (see include/bootweb.h), so an
    # override is only forwarded when one was asked for.
    sg_base = (['-DBW_BASE_SG350H="' + args.sg350h_base + '"'] if args.sg350h_base else [])
    host_flags = [*flags, *(["-fsanitize=undefined", "-fsanitize-trap=undefined"] if args.ubsan else [])]
    command = [str(zig), "cc", *host_flags, *map(str, SOURCES), "-shared"]
    if sys.platform != "win32":
        command += ["-fPIC"]
    subprocess.run([*command, *sg_base,
                    "-o", str(build / ("bootweb" + suffix))], check=True)
    if args.test_core:
        subprocess.run([*command, '-DBW_TEST_BASE="' + fake + '"',
                        '-DBW_TEST_BASE_SG350H="' + fake_sg350h + '"', "-o",
                        str(build / ("bootweb-test" + suffix))], check=True)
    if not args.host_only or args.test_service:
        # web/ is split into markup, CSS and two scripts for review and for
        # tests/page_slice.js; the device gets ONE document with everything
        # inlined (no filesystem, CSP allows inline only).
        try:
            html = page.render()
        except ValueError as error:
            parser.error(str(error))
        (build / "web.inc").write_text(
            "static const unsigned char bw_page[]={" + ",".join(map(str, html)) + "};\n",
            encoding="utf-8", newline="\n")
    if args.test_service:
        # The service test presets layout 2 (an SG350H unit has no on-flash
        # partition DTB to probe) and exercises the cross-target routes
        # /api/upload/{stock,zwrt}.
        subprocess.run([*command, str(ROOT / "src/service.c"), '-DBW_TEST_BASE="' + fake + '"',
                        '-DBW_TEST_BASE_SG350H="' + fake_sg350h + '"', "-DBW_PLATFORM_SG350H=1",
                        "-o", str(build / ("bootweb-service-test-sg350h" + suffix))], check=True)
    if not args.host_only or args.test_net:
        lwip = args.lwip_dir.resolve()
        net_sources = lwip_sources(lwip)
        if not all(p.is_file() for p in net_sources):
            parser.error("provide --lwip-dir pointing to a complete lwIP src/ directory")
    if args.test_net:
        subprocess.run([str(zig), "cc", *host_flags, "-I" + str(ROOT / "adapter/lwip"),
                        "-I" + str(lwip / "include"), *map(str, net_sources),
                        str(ROOT / "src/hash.c"), "-shared", *([] if sys.platform == "win32" else ["-fPIC"]),
                        "-o", str(build / ("bootweb-net-test" + suffix))], check=True)
    if not args.host_only:
        # There is exactly one device build, so it is what you get by default:
        # no flag selects it. What keeps a bad write out is policy, not a
        # missing symbol -- the protected regions, the write floor, the
        # layout/window checks and the runtime fingerprint gate all stay in
        # the path. --unadapted swaps in the unconditional hard stop for the
        # offline verification report.
        platform = ["-DBW_PLATFORM_SG350H=1"]
        if args.unadapted:
            attach = [str(ROOT / "adapter/vendor_unverified.c"), *sg_base, *platform]
            name = "bootweb-unadapted-sg350h"
        else:
            define = ["-DBW_VENDOR_RAM_ENABLE=1",
                      "-DBW_VENDOR_WRITE_ENABLE=1",
                      '-DBW_INSTALLED_BASE="' + INSTALLED_STAGE2 + '"',
                      *sg_base, *platform]
            if args.vendor_debug:
                define.append("-DBW_VENDOR_DEBUG=1")
            if uboot_mode:
                define.append("-DBW_UBOOT_WRITE_MODE=%d" % uboot_mode)
            name = "bootweb-sg350h"
            if uboot_mode == 1:
                name += "-ubootcode"
            elif uboot_mode == 2:
                name += "-ubootwrite"
            if args.reset_only:
                # Network-silent flavour: entry waits in a GPIO-only window
                # before touching eth/lwIP. Kept as a separate output so the
                # default dual-trigger image is never overwritten. Append to
                # flags (not net_flags): flags was already expanded from
                # net_flags before this point.
                flags.append("-DBW_RESET_ONLY=1")
                name += "-resetonly"
            attach = [str(ROOT / "adapter/vendor_ram.c"), *define]
        elf = build / (name + ".elf")
        ld = ROOT / "adapter/standalone.ld"
        # bootweb is loaded at 0x93000000 (docs/INSTALL-SG350H.md).
        ld = build / "standalone-93000000.ld"
        ld.write_text(
            (ROOT / "adapter/standalone.ld").read_text(encoding="utf-8")
            .replace("0x98000000", "0x93000000"), encoding="utf-8")
        link = ["-Wl,-T," + str(ld), "-Wl,-e,bootweb_standalone"]
        subprocess.run([str(zig), "cc", *flags, "-target", "aarch64-freestanding-none",
                        "-ffreestanding", "-ffixed-x18", "-fno-stack-protector", "-mno-outline-atomics", "-nostdlib",
                        "-I" + str(ROOT / "adapter/lwip"), "-I" + str(lwip / "include"),
                        *map(str, net_sources),
                        *map(str, SOURCES), str(ROOT / "src/service.c"),
                        *attach, str(ROOT / "adapter/entry.c"),
                        *link, "-o", str(elf)], check=True)
        subprocess.run([str(zig), "objcopy", "--output-target", "binary", str(elf),
                        str(build / (name + ".bin"))], check=True)
    if args.unadapted:
        print("Built C core. Native output is UNADAPTED / NOT FLASHABLE; no device was contacted.")
    else:
        if uboot_mode == 2:
            open_text = ("the whole vendor boot region 0x0..0x180000 (BTL + U-Boot) is "
                         "OPEN -- a bad write there removes the only on-flash writer and "
                         "needs the TTL recovery procedure")
        elif uboot_mode == 1:
            open_text = ("the U-Boot code 0x20000..0x180000 is OPEN (opt-in); only the BTL "
                         "erase block 0x0..0x20000 stays closed, so a bad U-Boot write is "
                         "still recoverable over TTL")
        else:
            open_text = ("the U-Boot code region 0x0..0x180000 stays closed (the default "
                         "policy; use --allow-uboot-write code|all for an opt-in build)")
        print("Built C core. Device build: single-partition restore, the bootcmd editor, the "
              "overlay clear and the whole-system install are live above 0x%06x; "
              % (0 if uboot_mode == 2 else 0x20000 if uboot_mode == 1 else 0x180000) +
              open_text + "; the bootweb window inside others is "
              "writable now; stage2/recovery stay locked. No device was contacted.")


if __name__ == "__main__":
    main()
