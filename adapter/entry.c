/* SPDX-License-Identifier: GPL-2.0-only */
#include "platform.h"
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
#define BW_RESET_PINMUX   0x10e20000u
#define BW_RESET_MUX_MASK 0x60000000u  /* bits[30:29] */
#define BW_RESET_MUX_GPIO 0x20000000u  /* bits[30:29] = 01 */
#define BW_RESET_DATA     0x10d10014u
#define BW_RESET_BIT      1u
#endif
/* How long to wait for a press before falling back to a normal boot. Measured
 * cold-boot timing (F7005MV3, 2026-11-18): vendor key check ~3.4 s after
 * power-on, this entry ~3.7 s, so without a wait the usable press window is
 * only ~0.3 s. 3 s widens it to ~3.3 s. */
#define BW_GATE_WAIT_MS   3000u

/* Polled UART output for the Reset gate. Same ZTE variant map as
 * vendor_ram.c (DR=0x04); a short busy gap keeps the 16-deep TX FIFO safe
 * without needing the FR register. Everything here runs before any U-Boot
 * ABI call, so it stays self-contained. */
#define BW_GATE_UART_BASE 0x10d0d000u
#define BW_GATE_UART_DR   0x04u
static void bw_gate_putc(char c) {
    volatile uint32_t *dr = (volatile uint32_t *)(BW_GATE_UART_BASE + BW_GATE_UART_DR);
    uint32_t gap = 200000u;
    *dr = (uint32_t)(unsigned char)c;
    while (gap--) __asm__ volatile("nop");
}
static void bw_gate_puts(const char *s) { while (*s) bw_gate_putc(*s++); }

#if !BW_PLATFORM_SG350H
static uint64_t bw_gate_milliseconds(void *context) {
    uint64_t frq, v;
    (void)context;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    uint64_t per_ms = frq / 1000u;
    if (!per_ms) per_ms = 1;
    return v / per_ms;
}
static void bw_gate_poll(void *context) {
    volatile uint32_t spin = 20000u;
    (void)context;
    while (spin--) __asm__ volatile("nop");
}
#endif /* !BW_PLATFORM_SG350H */
#if !BW_PLATFORM_SG350H
static int bw_reset_pressed(void *context) {
    volatile uint32_t *data = (volatile uint32_t *)BW_RESET_DATA;
    (void)context;
    return (*data & BW_RESET_BIT) ? 0 : 1;  /* active-low: 0 = pressed */
}
#endif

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
static void bw_led_apply(int on) { (void)on; }
static int bw_led_init(void) { return 0; }
static void bw_led_cb(void *context, int on) { (void)context; (void)on; }
static void bw_led_off(void) { }
static void bw_led_restore(void) { }
static void bw_led_service_ready(void) { }
#else
/* SG350H: the LED GPIOs have not been bench-measured, so these four stubs
 * exist only to make bootweb_entry's calls compile away to nothing. The
 * gate-only helpers (bw_led_apply/bw_led_cb/bw_led_ready) are not compiled. */
static int bw_led_init(void) { return 0; }
static void bw_led_off(void) { }
static void bw_led_restore(void) { }
static void bw_led_service_ready(void) { }
#endif
#endif

/* SG350H bring-up: the Reset key sits on gpio0 line0 (vendor DTS keys@restore,
 * ZWRT button-reset), but this board's pinctrl mapping for that bank has not
 * been bench-verified, and the iron law forbids touching an unverified GPIO
 * mux. Service entry is therefore only via `bootm 0x93000000 serve`; the gate
 * gate below is compiled out and no GPIO register is read or written. */
#if !BW_PLATFORM_SG350H
static int bw_reset_gate(void) {
    volatile uint32_t *pinmux = (volatile uint32_t *)BW_RESET_PINMUX;
    uint32_t orig = *pinmux;
    struct bw_entry_io io;
    int rc;
    *pinmux = (orig & ~BW_RESET_MUX_MASK) | BW_RESET_MUX_GPIO;
    if ((*pinmux & BW_RESET_MUX_MASK) != BW_RESET_MUX_GPIO) {
        *pinmux = orig;         /* verify failed: restore, fail-safe normal boot */
        return 0;
    }
    /* Claim the lamps for the whole gate. The 3 s wait window is itself the
     * cue to press Reset, so the four LAN lamps blink at 250 ms throughout the
     * window and keep the same rhythm while the key is held; only entering the
     * service switches to the 3-blink ready pattern. A normal boot pays the
     * same 3 s and then restores mux/DIR below. */
    bw_led_init();
    io.context = 0;
    /* Both pins have been bench-measured for press/release and polarity. */
    io.gpio_verified = 1;
    io.pressed = bw_reset_pressed;
    io.milliseconds = bw_gate_milliseconds;
    io.poll = bw_gate_poll;
    io.led = bw_led_cb;
    /* Press window. The F7005 vendor U-Boot samples the same key right after
     * its network init and, if held, takes the TFTP upgrade branch; this entry
     * runs only ~0.3 s later, so the operator has almost no usable window.
     * Wait up to BW_GATE_WAIT_MS for a press before starting the 3 s hold; a
     * key that is already down costs no extra time. A boot without the button
     * pays the full wait, which is why the value stays small. */
    {
        uint64_t start = bw_gate_milliseconds(0);
        uint64_t elapsed;
        int last_step = -1;
        int led = -1;
        bw_gate_puts("\r\n[bootweb] hold Reset for 3s to enter service; waiting 3s: ");
        while (!bw_reset_pressed(0)) {
            elapsed = bw_gate_milliseconds(0) - start;
            if (elapsed >= BW_GATE_WAIT_MS) break;
            /* Window cue: 250 ms on / 250 ms off, the same rhythm the held-key
             * heartbeat uses, so nothing changes when the key goes down. */
            if (bw_led_ready) {
                int on = ((elapsed / 250u) & 1u) == 0;
                if (on != led) { led = on; bw_led_apply(on); }
            }
            if ((int)(elapsed / 500u) != last_step) {
                last_step = (int)(elapsed / 500u);
                bw_gate_putc('#');
            }
            bw_gate_poll(0);
        }
        if (bw_reset_pressed(0))
            bw_gate_puts("\r\n[bootweb] Reset down: keep holding 3s ...\r\n");
        else
            bw_gate_puts("\r\n[bootweb] no Reset press: normal boot\r\n");
    }
    rc = bw_reset_entry(&io);
    bw_gate_puts(rc == 1 ? "[bootweb] gate: service mode\r\n"
                         : "[bootweb] gate: normal boot\r\n");
    if (rc != 1) {              /* normal boot: leave the lamps as we found them */
        bw_led_off();
        bw_led_restore();
    }
    *pinmux = orig;             /* restore the Reset pin mux after sampling */
    return rc == 1 ? 1 : 0;     /* 1 = held 3s, else normal boot */
}
#endif /* !BW_PLATFORM_SG350H */

int bootweb_entry(int argc,char *const argv[]) {
    struct bw_platform p;unsigned char *b;int gate,force,i;
    /* U-Boot enters here with x18 = gd. This image is built without a reserved
     * x18, so capture it before any compiled body (including the BSS wipe) can
     * reuse the register; vendor_ram.c restores it around every call back into
     * the resident U-Boot code. */
    __asm__ volatile("str x18, %0" :: "m"(bw_entry_x18) : "memory");
    /* Called by a VERIFIED command ABI, retaining the caller's SP/x18.
     * 0x98000000 is selected from the measured DRAM map, but entry is still
     * unproven until the serial test in section D. */
    for(b=__bss_start;b<__bss_end;b++)*b=0;memset(&p,0,sizeof(p));
    /* Second entry of the same bootm (BOOTM_STATE_OS_GO after FAKE_GO):
     * everything already ran on the first entry, so just return and let the
     * boot command continue. Only reachable when the first entry returned,
     * i.e. the Reset gate did not enter service mode. */
    if(bw_entry_stage==2) {
        bw_gate_puts("[bootweb] duplicate entry in same bootm: skipped\r\n");
        return 0;
    }
    bw_entry_stage=2;
    /* Manual override (2026-11-09): `bootm 0x98000000 serve` passes "serve"
     * as a standalone-image argument, forcing service mode without the
     * Reset-button 3 s hold and without touching the pinmux. U-Boot's
     * standalone boot calls entry(argc - 1, &argv[1]), so the flag lands in
     * argv[0]; scan the whole vector. No argument keeps the original gate. */
    force=0;
    if(argc>0&&argv)for(i=0;i<argc;i++)if(argv[i]&&!strcmp(argv[i],"serve"))force=1;
    if(force)bw_led_init();   /* no key to press: claim lamps for the ready blink */
    /* V3 Reset gate: held 3 s -> service. Not held: still probe read-only so a
     * factory-sentinel or broken env can fail safe into the service too.
     * F7005MV3 uses gpio0 line4 (pin3) and the D840N uses gpio0 line0
     * (pin14); bw_reset_gate() selects the right pair at compile time. */
#if BW_PLATFORM_SG350H
    gate=force;                 /* serve flag only; no unverified GPIO is touched */
#else
    gate=force?1:bw_reset_gate();
#endif
    if(gate)bw_led_service_ready();   /* 3 short blinks, then steady on */
    if(bw_vendor_probe(&p)) {
        if(!gate) { bw_led_off(); bw_led_restore(); }
        return gate?1:0;
    }
    /* The D840N env block lives at 0x180000; the F7005 one is at 0x280000 and
     * carries a different template, so layout 1 deliberately reports it as
     * unknown and never repairs it (see service.c).  Probing 0x180000 here
     * would read U-Boot's own image, fail the CRC and force the web service on
     * every normal boot. */
#if BW_PLATFORM_SG350H
    if(!gate&&(p.layout==BW_LAYOUT_SG350H||p.layout==BW_LAYOUT_SG350H_STOCK)) {
        /* Network-triggered recovery (2026-12-03): an unattended boot brings
         * the link up and listens for a browser for BW_PROBE_WINDOW_MS. The
         * first real request turns this into the normal service; no request
         * returns 0, so the bootcmd that launched this image (`bootm ...;
         * zxboot`) continues into the installed system. Every failure is a
         * normal boot, never a hang, and probe mode never writes flash. */
#if BW_PROBE_WINDOW_MS
        if(!bw_vendor_net(&p)) {
            bw_gate_puts("[bootweb] probe window open\r\n");
            p.probe_ms=BW_PROBE_WINDOW_MS;
            bw_serve(&p);
            bw_gate_puts("[bootweb] probe window closed: continuing boot\r\n");
        }
#endif
        bw_led_off(); bw_led_restore();
        return 0;
    }
#endif
    if(!gate&&(p.layout==BW_LAYOUT_F7005||
               p.layout==BW_LAYOUT_SG350H||
               p.layout==BW_LAYOUT_SG350H_STOCK)) {
        /* F7005MV3: its env template is unknown. SG350H: the env is the 512 KiB
         * vendor block whose service policy is not wired yet, so the image
         * serves only on the explicit `serve` flag and every unattended boot
         * stays a normal boot. */
        bw_led_off(); bw_led_restore();
        return 0;
    }
    if(!gate&&!bw_env_needs_service(&p.nand,p.scratch,p.scratch_capacity)) {
        bw_led_off(); bw_led_restore();
        return 0;
    }
    if(bw_vendor_net(&p))return 1;
    return bw_serve(&p);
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
