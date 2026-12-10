/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_PLATFORM_H
#define BW_PLATFORM_H
#include "bootweb.h"
/* Network streams are provided by a small TCP stack (e.g. lwIP raw API) over
 * vendor Ethernet TX/RX. This interface NEVER exports a U-Boot shell runner.
 * recv/send return byte count or <=0; accept returns >0 stream, 0 none, <0 error.
 * poll MUST keep Ethernet and the VERIFIED watchdog path alive. */
struct bw_platform {
    struct bw_port nand;
    void *context;
    uint8_t *upload;
    size_t upload_capacity;
    void *scratch;
    size_t scratch_capacity;
    char token[65]; /* device entropy, NOT derived from public MAC/time */
    uint32_t layout;
    int (*listen)(void *, uint32_t ipv4, uint16_t port);
    int (*accept)(void *);
    int (*recv)(void *, int stream, void *, size_t, uint32_t timeout_ms);
    int (*send)(void *, int stream, const void *, size_t);
    void (*close)(void *, int stream);
    void (*poll)(void *);
    uint64_t (*milliseconds)(void *);
    int (*reboot)(void *);
    /* Optional serial-side exit for RAM trials, checked only BETWEEN tasks.
     * No HTTP route exposes this. Never abandons an accepted flash task. */
    int (*stop_requested)(void *);
    /* Non-zero = the single boot-time entry window, in milliseconds. Both
     * GET /recover and a BW_RESET_HOLD_MS Reset hold can arm the service before
     * it ends; once armed it runs until reboot. With no entry by the deadline
     * bw_serve() returns and bootcmd boots the installed system. 0 = no
     * automatic window (explicit `bootm ... serve` only). */
    uint32_t window_ms;
    /* Set to 1 by the platform's poll hook once the Reset key has been held
     * continuously for BW_RESET_HOLD_MS inside the window. bw_serve() reads it
     * to arm the service without a /recover request. Sampling lives in the
     * adapter so key detection and lwIP keepalive share the same poll loop. */
    uint32_t key_entry;
    /* Optional read-only serial log snapshot (boot-time diagnostics). Copies
     * up to cap bytes into dst, NUL-terminated, returns bytes copied. NULL on
     * platforms without a UART log buffer. Never exposed as a write route. */
    size_t (*serial_log)(char *dst, size_t cap);
    /* Optional diagnostic writer: emits to the UART AND the /api/log ring,
     * so a line printed by the entry gate is visible on both the serial cable
     * and the self-test page. NULL on adapters without a log buffer. */
    void (*log)(const char *text);
    /* One-shot RAM boot (SG350H vendor U-Boot only). Handed a validated
     * ZTE-wrapped initramfs FIT already sitting in the upload buffer; the
     * adapter locates do_bootm at runtime, restores the RX hook and jumps.
     * It never returns on success. NULL on every platform/test adapter, which
     * makes /api/ram-boot fail closed. */
    int (*ram_boot)(void *context, void *fit, size_t fit_len);
    /* Set to 1 by the platform's poll hook while the Reset key is physically
     * DOWN, cleared on release. bw_serve() uses this to hold the boot window
     * open past its deadline while a press that STARTED inside the window is
     * still being held, so the operator gets to finish the full
     * BW_RESET_HOLD_MS instead of having a late press silently discarded.
     * This is a physical-only extension: no network request can set it. */
    uint32_t key_down;
    /* Optional "can a frame arrive at all" probe, polled by bw_serve() only
     * while the boot window is open and unarmed. Returns non-zero once the
     * adapter has proof that the receive path is alive: a switch port is
     * forwarding to the CPU port again, or a frame was already received.
     * While it returns 0 the link is still negotiating, so inbound packets
     * cannot reach the listener and a fixed deadline would expire unused
     * (see BW_LINK_WAIT_MS). bw_serve() slides the deadline forward for at
     * most BW_LINK_WAIT_MS in that case, then lets it expire normally.
     * NULL = no gating: the deadline is fixed, exactly as before, and that
     * is what every test adapter and the non-SG350H platforms use. */
    int (*rx_alive)(void *context);
};
BW_API int bw_serve(struct bw_platform *);
int bw_vendor_attach(struct bw_platform *, int argc, char *const argv[]);
/* Split for the entry gate: probe = read-only U-Boot/NAND bring-up, net = lwIP
 * + eth start. A normal boot runs probe only to inspect the env block. */
int bw_vendor_probe(struct bw_platform *);
int bw_vendor_net(struct bw_platform *);
#endif
