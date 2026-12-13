/* SPDX-License-Identifier: GPL-2.0-only */
#include "platform.h"
/* Reset-only entry (tools/build.py --reset-only): the network is NOT brought
 * up by default. After the read-only probe the image waits inside the same
 * BW_BOOT_WINDOW_MS, polling ONLY the Reset GPIO -- no eth_init, no GPY211C
 * revive, no lwIP, no RX hook. A BW_RESET_HOLD_MS hold then starts the
 * network and the service; no hold returns to U-Boot with lan1 untouched, so
 * the kernel receives the PHY/SerDes state exactly as the vendor U-Boot left
 * it. This is the build for sites that saw 2.5G trouble and want bootweb to
 * stay completely off the wire unless a human explicitly asks for it. */
#ifndef BW_RESET_ONLY
#define BW_RESET_ONLY 0
#endif
extern unsigned char __bss_start[],__bss_end[];
/* Lives in .data (a non-zero initialiser keeps it out of BSS), so the wipe
 * below cannot clear the value captured on the first instructions. */
uintptr_t bw_entry_x18 = 1;
/* Also in .data for the same reason. bootm's state machine calls the OS boot
 * function once per requested state: BOOTM_STATE_OS_PREP, then
 * BOOTM_STATE_OS_FAKE_GO (compiled only with CONFIG_TRACE), then
 * BOOTM_STATE_OS_GO. Every other boot function (do_bootm_linux etc.) starts
 * with `if (flag != BOOTM_STATE_OS_GO) return 0;`, but do_bootm_standalone()
 * in v2021.01 ignores flag and calls the entry unconditionally. Measured on
 * this board: two entries per `bootm` (PREP + GO; CONFIG_TRACE is off, else it
 * would be three). serve mode never returns, so only the Reset-gate path
 * showed the duplicate (two 3 s waits, two probe dumps).
 * 1 = image not entered yet, 2 = already entered once since it was loaded;
 * U-Boot does not reload the image between the calls, so .data persists. */
uintptr_t bw_entry_stage = 1;
void *memcpy(void *dst,const void *src,size_t n) {unsigned char *d=dst;const unsigned char *s=src;while(n--)*d++=*s++;return dst;}
void *memset(void *dst,int value,size_t n) {unsigned char *d=dst;while(n--)*d++=(unsigned char)value;return dst;}
void *memmove(void *dst,const void *src,size_t n) {
    unsigned char *d=dst;const unsigned char *s=src;size_t i;
    if((uintptr_t)d<(uintptr_t)s)for(i=0;i<n;i++)d[i]=s[i];else while(n){n--;d[n]=s[n];}return dst;
}
int memcmp(const void *a,const void *b,size_t n) {
    const unsigned char *x=a,*y=b;size_t i;for(i=0;i<n;i++)if(x[i]!=y[i])return x[i]-y[i];return 0;
}
size_t strlen(const char *s) {size_t n=0;while(s[n])n++;return n;}
int strcmp(const char *a,const char *b) {while(*a&&*a==*b){a++;b++;}return (unsigned char)*a-(unsigned char)*b;}
int strncmp(const char *a,const char *b,size_t n) {while(n&&*a&&*a==*b){a++;b++;n--;}return n?(unsigned char)*a-(unsigned char)*b:0;}
int atoi(const char *s) {
    int sign=1;uint32_t v=0;
    while(*s==' '||*s=='\t'||*s=='\r'||*s=='\n')s++;
    if(*s=='-'||*s=='+'){if(*s=='-')sign=-1;s++;}
    while(*s>='0'&&*s<='9'){uint32_t d=(uint32_t)(*s++-'0');if(v>(2147483647u-d)/10)return sign>0?2147483647:-2147483647;v=v*10+d;}
    return sign*(int)v;
}
/* ---- V3 Reset entry gate ----------------------------------------------
 * Sample the physical Reset button before any U-Boot ABI / lwIP work.
 * Not pressed (or released before 3 s) → return to U-Boot immediately.
 * Held >= 3 s → proceed to bw_vendor_attach.
 *
 * Pin map, SG350H (runtime DT + debugfs verified 2026-12-05):
 *   Reset = gpio0 line0 = pinctrl pin14
 *   pin14 mux  = 0x10e20000 bits[30:29], GPIO function = 01
 *   data       = 0x10d10014 bit0, active-low (0 = pressed)
 *   Evidence: keys/button-reset gpios=<&gpio0 0 1>, gpio-ranges line0→pin14,
 *   debugfs pinctrl "pin 14 (p0-14): GPIO 10d10000.gpio:512", debugfs gpio
 *   "gpio-0 (|reset) in hi" → held "in lo". Field offset cross-checked in the
 *   vendor U-Boot binary: its pinctrl dump uses `ubfx x1,x0,#1,#2` for pin0,
 *   i.e. pinN = [2N+2:2N+1], so pin14 = [30:29].
 *
 * Pin map, SK-D840N (V1 bench-verified 2026-11-08):
 *   Reset = gpio0 line0 = pinctrl pin14
 *   pin14 mux  = 0x10e20000 bits[30:29], GPIO function = 01
 *   data       = 0x10d10014 bit0, active-low (0 = pressed)
 *
 * Pin map, F7005MV3 (bench-measured 2026-11-18):
 *   Reset = gpio0 line4 = pinctrl pin3 (gpio-ranges: line 1..14 -> pin 0..13)
 *   pin3 mux   = 0x10e20000 bits[11:9], GPIO function = 11
 *   data       = 0x10d10014 bit4, active-low (1 released, 0 pressed)
 *   Measured by scanning gpiotest gvalue 0..69 with the key released and
 *   held: only line 4 changes, so line 0 (the D840N pin) can never gate here.
 *
 * U-Boot defaults the D840N pin to 00 (non-GPIO), so the input path is
 * closed until we RMW it to 01. The F7005 pin already reads as GPIO (11) in
 * the vendor U-Boot, and the RMW is a no-op there. The original value is
 * always restored after sampling.
 * Iron law: never touch GPIO DIR/output registers (read-only input). */
#if BW_PLATFORM_F7005
#define BW_RESET_PINMUX   0x10e20000u
#define BW_RESET_MUX_MASK 0x00000e00u  /* bits[11:9] */
#define BW_RESET_MUX_GPIO 0x00000600u  /* bits[11:9] = 11 */
#define BW_RESET_DATA     0x10d10014u
#define BW_RESET_BIT      0x10u        /* mask for line 4, not the bit number */
#else
/* SG350H and SK-D840N share this mapping (both: gpio0 line0 = pinctrl pin14). */
#define BW_RESET_PINMUX   0x10e20000u
#define BW_RESET_MUX_MASK 0x60000000u  /* bits[30:29] */
#define BW_RESET_MUX_GPIO 0x20000000u  /* bits[30:29] = 01 */
#define BW_RESET_DATA     0x10d10014u
#define BW_RESET_BIT      1u
#endif
/* ONE window, not three timers. The old flow blocked the boot in a 3 s
 * "wait for a press" gate, then held the key for 3 s, and only afterwards
 * opened a separate 5 s HTTP probe -- so /recover could not work while the
 * key was being sampled and an unattended boot paid two waits. Now the
 * listener starts first and the key is sampled from the platform poll hook:
 * inside BW_BOOT_WINDOW_MS (default 10 s) both GET /recover and a
 * BW_RESET_HOLD_MS (3 s) Reset hold arm the service, in parallel, at any
 * point in the window. Once armed the service stays until reboot; with no
 * entry by the deadline bootcmd continues into the installed system.
 * tools/build.py --window-ms is the ONLY time knob; 0 disables the window. */

/* Polled UART output for the Reset gate. Same ZTE variant map as
 * vendor_ram.c (DR=0x04); a short busy gap keeps the 16-deep TX FIFO safe
 * without needing the FR register. Everything here runs before any U-Boot
 * ABI call, so it stays self-contained. */
#define BW_GATE_UART_BASE 0x10d0d000u
#define BW_GATE_UART_DR   0x04u
#define BW_GATE_UART_FR   0x14u   /* ZTE variant: FR at +0x14, not PL011 0x18 */
static void bw_gate_putc(char c) {
    volatile uint32_t *dr = (volatile uint32_t *)(BW_GATE_UART_BASE + BW_GATE_UART_DR);
    uint32_t gap = 200000u;
    *dr = (uint32_t)(unsigned char)c;
    while (gap--) __asm__ volatile("nop");
}
static void bw_gate_puts(const char *s) { while (*s) bw_gate_putc(*s++); }
/* Non-blocking read of one serial character, for the window's "press any key
 * to enter" trigger. Register layout is taken from the vendor boot.bin serial
 * routines (0x88001a00 getc / 0x88001a24 tstc, base 0x10d0d000), not guessed:
 *   FR +0x14 bit4 = 1 -> RX FIFO empty; 0 -> a byte is waiting.
 *   DR +0x04       -> read that byte (this consumes it).
 * tstc was verified as `ldr w,[x,#0x14]; eor #0x10; ubfx #4,1` (returns
 * !FR.bit4). We never touch baud/mux/FIFO config: U-Boot owns the UART and has
 * already initialized it; we only poll two registers. Returns -1 when empty. */
static int bw_gate_uart_key(void) {
    volatile uint32_t *fr = (volatile uint32_t *)(BW_GATE_UART_BASE + BW_GATE_UART_FR);
    volatile uint32_t *dr = (volatile uint32_t *)(BW_GATE_UART_BASE + BW_GATE_UART_DR);
    if (*fr & 0x10u) return -1;          /* bit4 set = RX empty */
    return (int)(*dr & 0xffu);           /* consume the pending byte */
}
/* Discard bytes already sitting in RX at window open. Without this, the
 * trailing Enter of the command that launched bootm (or autoboot noise) would
 * be taken as an immediate "key pressed" and drop us into the service on every
 * boot. Bounded so a stuck-low RXFE can never hang entry. */
static void bw_gate_uart_drain(void) {
    int guard = 64;
    while (guard-- && bw_gate_uart_key() >= 0) { }
}
/* Fixed-width hex into a string, so the pinmux evidence goes through p->log
 * (UART + /api/log ring) instead of only the UART. */
static void bw_gate_hex_string(uint32_t v, char out[9]) {
    static const char d[] = "0123456789abcdef";
    int i;
    for (i = 0; i < 8; i++) out[i] = d[(v >> (28 - 4 * i)) & 0xfu];
    out[8] = 0;
}
/* Unsigned decimal for the build-time window constants: they are overridable
 * per build, so the console message must print the value actually compiled in
 * rather than a hard-coded "120s". Unused on builds that never log one. */
static void __attribute__((unused)) bw_gate_dec32(uint32_t v) {
    char b[10];
    int i = 0;
    if (!v) { bw_gate_putc('0'); return; }
    while (v && i < (int)sizeof(b)) { b[i++] = (char)('0' + v % 10u); v /= 10u; }
    while (i) bw_gate_putc(b[--i]);
}

static uint64_t bw_gate_milliseconds(void *context) {
    uint64_t frq, v;
    (void)context;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    uint64_t per_ms = frq / 1000u;
    if (!per_ms) per_ms = 1;
    return v / per_ms;
}
/* Decimal into a NUL-terminated buffer. The entry-reason lines go through
 * p->log (UART *and* the /api/log ring), not just bw_gate_putc, so they must
 * be ordinary strings carrying the values that were actually compiled in. */
static void bw_gate_dec_string(uint32_t v, char out[12]) {
    char tmp[10];
    int i = 0, j = 0;
    if (!v) { out[0] = '0'; out[1] = 0; return; }
    while (v && i < (int)sizeof(tmp)) { tmp[i++] = (char)('0' + v % 10u); v /= 10u; }
    while (i) out[j++] = tmp[--i];
    out[j] = 0;
}
static int bw_reset_pressed(void *context) {
    volatile uint32_t *data = (volatile uint32_t *)BW_RESET_DATA;
    (void)context;
    return (*data & BW_RESET_BIT) ? 0 : 1;  /* active-low: 0 = pressed */
}

/* ---- Status LEDs (F7005MV3) ------------------------------------------
 * The four panel LAN lamps (LAN1/2.5G .. LAN4) are gpio4 offsets 2..5,
 * active-low.  By default the vendor leaves them in the "lan_ledN" pinctrl
 * function (mux value 0) for the PHY/LED engine, so they stay dark without
 * the vendor zxic,zx-leds driver.  The vendor itself switches these pins to
 * GPIO for manual brightness, so we do the same: gpio4 offset 2 is pinctrl
 * pin 62, so offsets 2..5 are pins 62..65, whose 1-bit mux fields live in
 * 0x10e20010 bits[8..11] (GPIO = 1; measured on the board with the lamps
 * visibly lit).
 *
 * Only that field and gpio4 bits 2..5 are written.  The Reset pin's mux is a
 * different register (0x10e20000) and is not touched here.  GPIO registers
 * are 16-bit (the driver uses readw/writew).  A normal-boot exit puts the mux
 * and DIR back; serve keeps them. */
#if BW_PLATFORM_F7005
#define BW_LED_BANK      0x10d10100u
#define BW_LED_SET       (BW_LED_BANK + 0x18u)
#define BW_LED_CLEAR     (BW_LED_BANK + 0x1cu)
#define BW_LED_BITS      0x003cu       /* gpio4 offsets 2..5 = LAN1..LAN4 */
#define BW_LED_MUX_REG   0x10e20010u
#define BW_LED_MUX_MASK  0x00000f00u   /* bits[8..11] = pinctrl pins 62..65 */
#define BW_LED_MUX_GPIO  0x00000f00u   /* GPIO function = 1 */
static uint32_t bw_led_mux_orig;
static uint16_t bw_led_dir_orig;
static int bw_led_ready;
static void bw_led_apply(int on) {
    volatile uint16_t *set = (volatile uint16_t *)BW_LED_SET;
    volatile uint16_t *clr = (volatile uint16_t *)BW_LED_CLEAR;
    if (on) *clr = BW_LED_BITS; else *set = BW_LED_BITS; /* active-low: 0 = lit */
}
static int bw_led_init(void) {
    volatile uint32_t *mux = (volatile uint32_t *)BW_LED_MUX_REG;
    volatile uint16_t *dir = (volatile uint16_t *)BW_LED_BANK;
    uint32_t orig;
    if (bw_led_ready) return 1;
    orig = *mux;
    *mux = (orig & ~BW_LED_MUX_MASK) | BW_LED_MUX_GPIO;
    if ((*mux & BW_LED_MUX_MASK) != BW_LED_MUX_GPIO) { *mux = orig; return 0; }
    bw_led_mux_orig = orig;
    bw_led_dir_orig = *dir;
    *(volatile uint16_t *)BW_LED_SET = BW_LED_BITS; /* preset high = unlit */
    *dir = (uint16_t)(bw_led_dir_orig | BW_LED_BITS);
    bw_led_ready = 1;
    return 1;
}
static void bw_led_cb(void *context, int on) {
    (void)context;
    if (bw_led_ready) bw_led_apply(on);
}
static void bw_led_off(void) { if (bw_led_ready) bw_led_apply(0); }
static void bw_led_restore(void) {
    if (!bw_led_ready) return;
    *(volatile uint16_t *)BW_LED_BANK = bw_led_dir_orig;
    *(volatile uint32_t *)BW_LED_MUX_REG = bw_led_mux_orig;
    bw_led_ready = 0;
}
static void bw_led_delay_ms(unsigned ms) {
    uint64_t t0 = bw_gate_milliseconds(0);
    while (bw_gate_milliseconds(0) - t0 < ms) { }
}
/* Three short blinks, then steady on: unambiguous "service is up". */
static void bw_led_service_ready(void) {
    int i;
    if (!bw_led_ready) return;
    for (i = 0; i < 3; i++) {
        bw_led_apply(1); bw_led_delay_ms(80);
        bw_led_apply(0); bw_led_delay_ms(80);
    }
    bw_led_apply(1);
}
#else
#if !BW_PLATFORM_SG350H
static int bw_led_ready;
static void __attribute__((unused)) bw_led_apply(int on) { (void)on; }
static int bw_led_init(void) { return 0; }
static void bw_led_cb(void *context, int on) { (void)context; (void)on; }
static void bw_led_off(void) { }
static void bw_led_restore(void) { }
static void bw_led_service_ready(void) { }
#else
/* SG350H LED handling.
 *
 * Normal builds keep the historical no-op stubs: the front-panel GPIOs were
 * never fully bench-measured, and writing them is exactly what disturbs
 * GPY211C in the foreign F7005-derived tree, so we do not touch them.
 *
 * The reset-only build is different -- it has no network/ping feedback, so the
 * boot window needs a visible cue. We use the two lamps the vendor U-Boot has
 * ALREADY configured as GPIO outputs in its early init (verified in boot.bin:
 * 0x880085cc sets gpio3 DIR bit15, 0x880086a8 sets gpio2 DIR bit2):
 *   PON = gpio3.15 (green, active-low)  bank 0x10d100c0 bit15
 *   LOS = gpio2.2  (red,   active-low)  bank 0x10d10080 bit2
 * Both are plain SoC GPIOs -- a DIFFERENT hardware block from MDIO1
 * (0x14f02000) and the Uni-SerDes (0x10e10070) that carry lan1. We only ever
 * write ONE bit to the bank's SET/CLEAR registers; pinmux and DIR are never
 * written, and the exact pre-window levels are restored on exit. Nothing in
 * here can reach the 2.5G PHY.
 *
 * The 250 ms cadence comes from bw_reset_only_window's heartbeat, so the
 * two lamps alternate green/red as a two-step chase for the whole window. */
#if BW_RESET_ONLY
#define BW_CHASE_PON_BANK  0x10d100c0u
#define BW_CHASE_PON_BIT   0x8000u        /* gpio3.15 */
#define BW_CHASE_LOS_BANK  0x10d10080u
#define BW_CHASE_LOS_BIT   0x0004u        /* gpio2.2  */
/* DATA reads the current level; SET/CLEAR are write-1-to-act. All three are
 * 16-bit in this controller (the kernel driver uses readw/writew). */
#define BW_CHASE_PON_DATA  (BW_CHASE_PON_BANK + 0x14u)
#define BW_CHASE_LOS_DATA  (BW_CHASE_LOS_BANK + 0x14u)
#define BW_CHASE_PON_SET   (BW_CHASE_PON_BANK + 0x18u)
#define BW_CHASE_PON_CLR   (BW_CHASE_PON_BANK + 0x1cu)
#define BW_CHASE_LOS_SET   (BW_CHASE_LOS_BANK + 0x18u)
#define BW_CHASE_LOS_CLR   (BW_CHASE_LOS_BANK + 0x1cu)
static int bw_led_ready;
static uint16_t bw_chase_orig_pon, bw_chase_orig_los;
static void bw_led_apply(int on) {
    /* active-low: writing 1 to CLEAR drives the line low = lamp lit. */
    if (on) { /* green on, red off */
        *(volatile uint16_t *)BW_CHASE_PON_CLR = BW_CHASE_PON_BIT;
        *(volatile uint16_t *)BW_CHASE_LOS_SET = BW_CHASE_LOS_BIT;
    } else {  /* red on, green off */
        *(volatile uint16_t *)BW_CHASE_PON_SET = BW_CHASE_PON_BIT;
        *(volatile uint16_t *)BW_CHASE_LOS_CLR = BW_CHASE_LOS_BIT;
    }
}
static int bw_led_init(void) {
    if (bw_led_ready) return 1;
    bw_chase_orig_pon = *(volatile uint16_t *)BW_CHASE_PON_DATA & BW_CHASE_PON_BIT;
    bw_chase_orig_los = *(volatile uint16_t *)BW_CHASE_LOS_DATA & BW_CHASE_LOS_BIT;
    bw_led_ready = 1;
    return 1;
}
static void bw_led_cb(void *context, int on) {
    (void)context;
    if (bw_led_ready) bw_led_apply(on);
}
static void bw_led_off(void) {
    if (!bw_led_ready) return;
    *(volatile uint16_t *)BW_CHASE_PON_SET = BW_CHASE_PON_BIT; /* both high = off */
    *(volatile uint16_t *)BW_CHASE_LOS_SET = BW_CHASE_LOS_BIT;
}
static void bw_led_restore(void) {
    if (!bw_led_ready) return;
    if (bw_chase_orig_pon) *(volatile uint16_t *)BW_CHASE_PON_SET = BW_CHASE_PON_BIT;
    else                   *(volatile uint16_t *)BW_CHASE_PON_CLR = BW_CHASE_PON_BIT;
    if (bw_chase_orig_los) *(volatile uint16_t *)BW_CHASE_LOS_SET = BW_CHASE_LOS_BIT;
    else                   *(volatile uint16_t *)BW_CHASE_LOS_CLR = BW_CHASE_LOS_BIT;
    bw_led_ready = 0;
}
static void bw_led_delay_ms(unsigned ms) {
    uint64_t t0 = bw_gate_milliseconds(0);
    while (bw_gate_milliseconds(0) - t0 < ms) { }
}
/* Reset held -> service armed: three quick blinks (chase stopped), then all
 * lamps off. This is the "window closed, service is up" cue. */
static void bw_led_service_ready(void) {
    if (!bw_led_ready) return;
    bw_led_apply(1); bw_led_delay_ms(100);
    bw_led_apply(0); bw_led_delay_ms(100);
    bw_led_apply(1); bw_led_delay_ms(100);
    bw_led_off();
}
#else
/* SG350H normal builds: LED GPIOs not bench-measured -- no-op stubs. */
static int bw_led_ready;
static void __attribute__((unused)) bw_led_apply(int on) { (void)on; }
static void bw_led_cb(void *context, int on) { (void)context; (void)on; }
static int bw_led_init(void) { return 0; }
static void bw_led_off(void) { }
static void bw_led_restore(void) { }
static void bw_led_service_ready(void) { }
#endif
#endif
#endif

/* SG350H and SK-D840N share the same pin: gpio0 line0 = pinctrl pin14, mux
 * field bits[30:29] (GPIO = 01), data 0x10d10014 bit0, active-low. The vendor
 * U-Boot leaves that field at 00 on both boards (it never uses the key), so the
 * gate claims the field with a read-modify-write, verifies the readback, then
 * samples and restores the original value on the way out.
 * Iron law: only the 2-bit mux field and the read-only DATA register are
 * touched; DIR and the output registers are never written. If the field offset
 * were wrong the gate simply never sees a press (the data bit would not move)
 * and the boot stays a normal boot. */
/* ---- Single-window Reset monitor --------------------------------------
 * The listener is already up when this starts. Instead of blocking the boot
 * while it waits for a key, wrap the platform poll hook: lwIP keeps serving
 * HTTP in the foreground while EVERY poll also samples the key. A press held
 * for BW_RESET_HOLD_MS sets p->key_entry, which bw_serve() treats exactly
 * like GET /recover. The 2-bit pinmux field is claimed for the whole window
 * and restored on the way out.
 * Iron law: only that mux field and the read-only DATA register are touched;
 * DIR and the output registers are never written. If the claim readback ever
 * fails, only the key trigger is disabled -- /recover still works. */
static struct bw_platform *bw_key_platform;
static void (*bw_key_net_poll)(void *context);
static uint32_t bw_key_mux_orig;
static uint64_t bw_key_down_at, bw_key_window_at;
static int bw_key_monitoring, bw_key_led_state, bw_key_step;

/* Diagnostic lines go through p->log (UART *and* the /api/log ring) when the
 * adapter provides it; the direct UART writer is the fallback. This is what
 * lets a key-triggered entry be told apart from /recover without a TTL cable. */
static void bw_entry_emit(struct bw_platform *p, const char *s) {
    if (p && p->log) p->log(s);
    else bw_gate_puts(s);
}
static void bw_window_log(struct bw_platform *p) {
    char win[12], hold[12];
    bw_gate_dec_string(BW_BOOT_WINDOW_MS, win);
    bw_gate_dec_string(BW_RESET_HOLD_MS, hold);
    bw_entry_emit(p, "\r\n[bootweb] window open: "); bw_entry_emit(p, win);
    bw_entry_emit(p, " ms -- GET /recover, hold Reset "); bw_entry_emit(p, hold);
    bw_entry_emit(p, " ms, or press any key\r\n");
}
static void bw_entry_log(struct bw_platform *p, const char *trigger) {
    char win[12], hold[12];
    bw_gate_dec_string(BW_BOOT_WINDOW_MS, win);
    bw_gate_dec_string(BW_RESET_HOLD_MS, hold);
    bw_entry_emit(p, "\r\n[bootweb] entry: "); bw_entry_emit(p, trigger);
    bw_entry_emit(p, " (Reset hold "); bw_entry_emit(p, hold);
    bw_entry_emit(p, " ms, window "); bw_entry_emit(p, win);
    bw_entry_emit(p, " ms)\r\n");
}

static void bw_key_pump(void *context) {
    uint64_t now;
    if (bw_key_net_poll) bw_key_net_poll(context);
    if (!bw_key_monitoring || !bw_key_platform || bw_key_platform->key_entry) return;
    now = bw_gate_milliseconds(0);
    /* Window cue: one '#' per 500 ms on the UART and a 250 ms lamp heartbeat.
     * Both run off the same clock the service uses (cntvct_el0 / cntfrq). */
    if ((int)((now - bw_key_window_at) / 500u) != bw_key_step) {
        bw_key_step = (int)((now - bw_key_window_at) / 500u);
        bw_gate_putc('#');
    }
    if (bw_led_ready) {
        int on = ((now - bw_key_window_at) / 250u) & 1u ? 0 : 1;
        if (on != bw_key_led_state) { bw_key_led_state = on; bw_led_cb(0, on); }
    }
    if (bw_gate_uart_key() >= 0) {
        bw_key_platform->key_entry = 1;   /* bw_serve() arms on its next loop */
        bw_entry_log(bw_key_platform, "uart-key");
        bw_led_service_ready();
        return;
    }
    if (!bw_reset_pressed(0)) {
        /* Released: drop the down flag so bw_serve() may close the window if
         * its deadline already passed while the key was held too briefly. */
        bw_key_down_at = 0;
        bw_key_platform->key_down = 0;
        return;
    }
    /* Physically down. Publish it to bw_serve() so the window deadline is
     * deferred until this hold either completes or the key is released. */
    bw_key_platform->key_down = 1;
    if (!bw_key_down_at) {
        char hold[12];
        bw_key_down_at = now ? now : 1u;   /* 0 is the "not held" sentinel */
        bw_gate_dec_string(BW_RESET_HOLD_MS, hold);
        bw_entry_emit(bw_key_platform, "\r\n[bootweb] reset: key down, hold ");
        bw_entry_emit(bw_key_platform, hold);
        bw_entry_emit(bw_key_platform, " ms ...\r\n");
    } else if (now - bw_key_down_at >= BW_RESET_HOLD_MS) {
        bw_key_platform->key_entry = 1;   /* bw_serve() arms on its next loop */
        bw_entry_log(bw_key_platform, "reset-key");
        bw_led_service_ready();
    }
}

/* Both monitor entry points are compiled even with --window-ms 0 (which keeps
 * only the explicit `serve` entry), so silence the unused-function diagnostic
 * rather than hiding half of the gate behind a second #if. */
static int __attribute__((unused)) bw_key_monitor_start(struct bw_platform *p) {
    volatile uint32_t *pinmux = (volatile uint32_t *)BW_RESET_PINMUX;
    volatile uint32_t *data = (volatile uint32_t *)BW_RESET_DATA;
    uint32_t orig = *pinmux;
    char hex[9];
    bw_key_platform = p;
    bw_key_net_poll = p->poll;
    bw_key_down_at = 0;
    bw_key_window_at = bw_gate_milliseconds(0);
    bw_key_step = -1;
    bw_key_led_state = -1;
    p->key_entry = 0;
    p->key_down = 0;
    bw_gate_uart_drain();   /* ignore bytes left over from the boot command */
    /* Register evidence: U-Boot leaves the field at 00; we claim only the
     * 2-bit field as GPIO, verify the readback, then sample DATA read-only. */
    bw_gate_hex_string(orig, hex);
    bw_entry_emit(p, "\r\n[bootweb] reset: mux="); bw_entry_emit(p, hex);
    if ((orig & BW_RESET_MUX_MASK) == BW_RESET_MUX_GPIO) {
        bw_entry_emit(p, " pin=gpio\r\n");
    } else {
        *pinmux = (orig & ~BW_RESET_MUX_MASK) | BW_RESET_MUX_GPIO;
        if ((*pinmux & BW_RESET_MUX_MASK) != BW_RESET_MUX_GPIO) {
            bw_gate_hex_string(*pinmux, hex);
            bw_entry_emit(p, " claim failed="); bw_entry_emit(p, hex);
            bw_entry_emit(p, ", restoring\r\n");
            *pinmux = orig;      /* verify failed: restore, keep /recover usable */
            return 0;
        }
        bw_gate_hex_string(*pinmux, hex);
        bw_entry_emit(p, " claimed="); bw_entry_emit(p, hex);
        bw_entry_emit(p, "\r\n");
    }
    bw_gate_hex_string(*data, hex);
    bw_entry_emit(p, "[bootweb] reset: data="); bw_entry_emit(p, hex);
    bw_entry_emit(p, (*data & BW_RESET_BIT) ? " released\r\n" : " pressed\r\n");
    bw_key_mux_orig = orig;
    bw_led_init();
    bw_key_monitoring = 1;
    p->poll = bw_key_pump;     /* from now on every lwIP poll samples the key */
    bw_window_log(p);
    return 1;
}
static void __attribute__((unused)) bw_key_monitor_stop(struct bw_platform *p) {
    if (!bw_key_monitoring) return;
    bw_key_monitoring = 0;
    p->key_down = 0;
    p->poll = bw_key_net_poll;
    if (!p->key_entry) { bw_led_off(); bw_led_restore(); }
    *(volatile uint32_t *)BW_RESET_PINMUX = bw_key_mux_orig;
    bw_key_platform = 0;
    bw_entry_emit(p, "\r\n[bootweb] service exited: continuing boot\r\n");
}

#if BW_RESET_ONLY
/* Reset-only entry window. Runs AFTER the read-only probe but BEFORE any
 * network work: p->poll is still bw_no_poll, eth is not initialized, and no
 * GPY211C/lan1 register is touched. Poll the Reset GPIO directly on the same
 * clock the service uses. A completed BW_RESET_HOLD_MS hold returns 1 (the
 * caller then brings up the network); expiry or a failed mux claim returns 0,
 * which is a plain boot with lan1 exactly as vendor U-Boot left it.
 * Only the 2-bit mux field and the read-only DATA register are touched; the
 * mux is always restored on the way out, DIR/output are never written. */
static int bw_reset_only_window(struct bw_platform *p, uint32_t window_ms) {
    volatile uint32_t *pinmux = (volatile uint32_t *)BW_RESET_PINMUX;
    volatile uint32_t *data = (volatile uint32_t *)BW_RESET_DATA;
    uint32_t orig = *pinmux;
    uint64_t start, now, down_at = 0;
    int step = -1, led = -1, entered = 0;
    char hex[9], win[12], hold_s[12];

    bw_gate_dec_string(window_ms, win);
    bw_gate_dec_string(BW_RESET_HOLD_MS, hold_s);
    bw_entry_emit(p, "\r\n[bootweb] reset-only window: "); bw_entry_emit(p, win);
    bw_entry_emit(p, " ms (no network) -- hold Reset "); bw_entry_emit(p, hold_s);
    bw_entry_emit(p, " ms or press any key to start service\r\n");

    /* Claim the pinmux field as GPIO and verify the readback. A failed claim
     * disables the key trigger but never blocks the boot. */
    bw_gate_hex_string(orig, hex);
    bw_entry_emit(p, "[bootweb] reset: mux="); bw_entry_emit(p, hex);
    if ((orig & BW_RESET_MUX_MASK) == BW_RESET_MUX_GPIO) {
        bw_entry_emit(p, " pin=gpio\r\n");
    } else {
        *pinmux = (orig & ~BW_RESET_MUX_MASK) | BW_RESET_MUX_GPIO;
        if ((*pinmux & BW_RESET_MUX_MASK) != BW_RESET_MUX_GPIO) {
            bw_gate_hex_string(*pinmux, hex);
            bw_entry_emit(p, " claim failed="); bw_entry_emit(p, hex);
            bw_entry_emit(p, ", restoring\r\n");
            *pinmux = orig;
            return 0;
        }
        bw_gate_hex_string(*pinmux, hex);
        bw_entry_emit(p, " claimed="); bw_entry_emit(p, hex);
        bw_entry_emit(p, "\r\n");
    }
    bw_gate_hex_string(*data, hex);
    bw_entry_emit(p, "[bootweb] reset: data="); bw_entry_emit(p, hex);
    bw_entry_emit(p, (*data & BW_RESET_BIT) ? " released\r\n" : " pressed\r\n");

    bw_led_init();
    bw_gate_uart_drain();               /* drop any pre-window serial bytes */
    start = bw_gate_milliseconds(0);
    for (;;) {
        now = bw_gate_milliseconds(0);
        /* # heartbeat per 500 ms + 250 ms LED, so an operator can see that
         * the hold is being counted. Both use the service clock. */
        if ((int)((now - start) / 500u) != step) {
            step = (int)((now - start) / 500u);
            bw_gate_putc('#');
        }
        if (bw_led_ready) {
            int on = ((now - start) / 250u) & 1u ? 0 : 1;
            if (on != led) { led = on; bw_led_cb(0, on); }
        }
        if (bw_gate_uart_key() >= 0) {
            entered = 1;
            bw_entry_log(p, "uart-key");
            bw_led_service_ready();
            break;
        }
        if (!bw_reset_pressed(0)) {
            down_at = 0;               /* released: drop a partial hold */
        } else {
            if (!down_at) {
                down_at = now ? now : 1u;
                bw_entry_emit(p, "\r\n[bootweb] reset: key down, hold ");
                bw_entry_emit(p, hold_s);
                bw_entry_emit(p, " ms ...\r\n");
            } else if (now - down_at >= BW_RESET_HOLD_MS) {
                entered = 1;
                bw_entry_log(p, "reset-key");
                bw_led_service_ready();
                break;
            }
        }
        if (now - start >= window_ms) break;
    }
    *pinmux = orig;                    /* always restore, held or not */
    if (!entered) {
        bw_led_off(); bw_led_restore();
        bw_entry_emit(p, "\r\n[bootweb] reset-only: no hold, continuing boot (network untouched)\r\n");
    }
    return entered;
}
#endif /* BW_RESET_ONLY */

int bootweb_entry(int argc,char *const argv[]) {
    struct bw_platform p;unsigned char *b;int force,i;
    /* U-Boot enters here with x18 = gd. This image is built without a reserved
     * x18, so capture it before any compiled body (including the BSS wipe) can
     * reuse the register; vendor_ram.c restores it around every call back into
     * the resident U-Boot code. */
    __asm__ volatile("str x18, %0" :: "m"(bw_entry_x18) : "memory");
    for(b=__bss_start;b<__bss_end;b++)*b=0;memset(&p,0,sizeof(p));
    /* Second entry of the same bootm (BOOTM_STATE_OS_GO after FAKE_GO):
     * everything already ran on the first entry, so just return and let the
     * boot command continue. Only reachable when the first entry returned,
     * i.e. nobody entered the service during the single window. */
    if(bw_entry_stage==2) {
        bw_gate_puts("[bootweb] duplicate entry in same bootm: skipped\r\n");
        return 0;
    }
    bw_entry_stage=2;
    /* `bootm 0x93000000 serve` is the manual override from the TTL console:
     * no window, no key, service stays up until reboot. U-Boot's standalone
     * boot calls entry(argc - 1, &argv[1]), so the flag lands in argv[0];
     * scan the whole vector. */
    force=0;
    if(argc>0&&argv)for(i=0;i<argc;i++)if(argv[i]&&!strcmp(argv[i],"serve"))force=1;
    /* Read-only bring-up first: nothing a key or a packet does may change what
     * this image is allowed to touch. Every failure below is a normal boot. */
    if(bw_vendor_probe(&p)) {bw_led_off();bw_led_restore();return 0;}
#if BW_RESET_ONLY
    /* Reset-only build: do NOT touch the network on a normal boot. The
     * explicit `serve` flag stays as the TTL console override and still
     * initializes the network. Otherwise poll the Reset GPIO in a plain
     * window while p->poll is still bw_no_poll; only a completed hold brings
     * up eth/lwIP. No hold means lan1 is handed to the kernel untouched. */
    if(force) {
        if(bw_vendor_net(&p)) {bw_led_off();bw_led_restore();return 0;}
        bw_led_init();bw_led_service_ready();
        bw_entry_log(&p,"serve");
        return bw_serve(&p);           /* window_ms = 0: run until reboot */
    }
#if BW_PLATFORM_SG350H && BW_BOOT_WINDOW_MS
    if(p.layout==BW_LAYOUT_SG350H||p.layout==BW_LAYOUT_SG350H_STOCK) {
        if(!bw_reset_only_window(&p,BW_BOOT_WINDOW_MS)) return 0;
        /* Hold completed: now, and only now, bring up the network. The key
         * was sampled with the network down, so install the normal lwIP poll
         * hook via bw_vendor_net(); no bw_key_monitor_start() here (its poll
         * wrapper would replace lwIP and there is no /recover trigger). */
        if(bw_vendor_net(&p)) {bw_led_off();bw_led_restore();return 0;}
        /* window_ms stays 0: once armed by the key, serve until reboot. */
        return bw_serve(&p);
    }
#endif
    /* --window-ms 0 or non-SG350H: no GPIO window, no network, no service. */
    bw_led_off();bw_led_restore();
    return 0;
#else
    /* The network MUST be up before the window starts: both triggers are
     * served from the very same bw_serve() loop, so neither may block the
     * other. That is the whole point of the single-window design. */
    if(bw_vendor_net(&p)) {bw_led_off();bw_led_restore();return 0;}
    if(force) {
        bw_led_init();bw_led_service_ready();
        bw_entry_log(&p,"serve");
        return bw_serve(&p);           /* window_ms = 0: run until reboot */
    }
#if BW_PLATFORM_SG350H && BW_BOOT_WINDOW_MS
    if(p.layout==BW_LAYOUT_SG350H||p.layout==BW_LAYOUT_SG350H_STOCK) {
        p.window_ms=BW_BOOT_WINDOW_MS;
        /* A failed pinmux claim only disables the key trigger; /recover stays
         * available for the whole window. The poll hook is restored on exit. */
        bw_key_monitor_start(&p);
        /* Returns on /api/boot, or when an unarmed window reaches its deadline
         * and bootcmd's `; zxboot` boots the installed system. */
        bw_serve(&p);
        bw_key_monitor_stop(&p);
        return 0;
    }
#endif
#endif /* BW_RESET_ONLY */
    /* --window-ms 0 (or a non-SG350H build): no automatic entry at all, only
     * the explicit `serve` above. p.window_ms stays 0. */
    bw_led_off();bw_led_restore();
    return 0;
}
/* uImage entry point. `bootm` starts a standalone image with the two-argument
 * application ABI (argc in w0, argv in x1) and the linker places this section
 * at the link address, so forward them unchanged. A four-argument cmd_tbl
 * trampoline here instead would read argc/argv from w2/x3 and silently drop
 * the `serve` flag. */
__attribute__((section(".text.entry")))
int bootweb_standalone(int argc,char *const argv[]) {
    return bootweb_entry(argc,argv);
}
/* Kept for a future RAM-only command registration: cmd_tbl uses the
 * FOUR-argument ABI (cmd, flags, argc, argv). Not an image entry point. */
int bootweb_command(void *command,int flags,int argc,char *const argv[]) {
    (void)command;(void)flags;return bootweb_entry(argc,argv);
}
