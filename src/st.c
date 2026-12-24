/* Minimal Atari ST machine for running a single TOS program (Time Bandit)
 * on the Musashi 68000 core, with high-level emulation of GEMDOS/BIOS/XBIOS. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <strings.h>
#include "st.h"
#include "cpu/m68k.h"
#include "rom_syms.h"
#include "rom_bin.h"
#include "p4_bin.h"

/* Network games need every player running the same game logic, or they drift apart. Bump
 * ST_GAME_REV whenever st.c changes how the game plays; changes to the 4-player patch (p4.s)
 * are picked up by themselves. */
#define ST_GAME_REV 1
uint32_t st_game_build(void) {
    uint32_t c = 0xFFFFFFFF;
    for (unsigned i = 0; i < p4_bin_len; i++) { c ^= p4_bin[i]; for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320 : c >> 1; }
    return ~c ^ (ST_GAME_REV * 0x9E3779B9u);
}
#include "p4_syms.h"

#define RAM_SIZE   0x100000u          /* 1 MB */
#define ROM_BASE   0xFC0000u
#define ROM_SIZE   0x10000u
#define CPU_HZ     8010612
#define LINES      313
#define CYC_LINE   512
#define FIRST_LINE 63                 /* first displayed line (PAL) */

static long frame_no;
static long ov_hook_frame = -1000;   /* last frame the game drew its playfield */
static uint8_t ram[RAM_SIZE];
static uint8_t rom[ROM_SIZE];
static int log_level = 1;
static int quit_flag;
static char data_dir[512];
/* ---- floppy disk model (.st / .stx) ---- */
typedef struct { uint8_t num, idtrk, idside, fdc; uint16_t size; uint8_t *data; } dsec_t;
typedef struct { int nsec; dsec_t sec[32]; uint8_t *image; int image_len; } dtrack_t;
static dtrack_t dtracks[86][2];
static int disk_loaded, disk_spt = 9, disk_sides = 2;

static void logf_(int lvl, const char *fmt, ...) {
    if (lvl > log_level) return;
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}
void st_set_log(int l) { log_level = l; }
int st_quit_requested(void) { return quit_flag; }

/* ------------------------------------------------------------------ */
/* low memory helpers                                                  */
static inline uint8_t  rd8(uint32_t a)  { a &= 0xFFFFFF; return a < RAM_SIZE ? ram[a] : 0; }
static inline uint16_t rd16(uint32_t a) { return (rd8(a) << 8) | rd8(a + 1); }
static inline uint32_t rd32(uint32_t a) { return ((uint32_t)rd16(a) << 16) | rd16(a + 2); }
static inline void wr8(uint32_t a, uint8_t v)   { a &= 0xFFFFFF; if (a < RAM_SIZE) ram[a] = v; }
static inline void wr16(uint32_t a, uint16_t v) { wr8(a, v >> 8); wr8(a + 1, v); }
static inline void wr32(uint32_t a, uint32_t v) { wr16(a, v >> 16); wr16(a + 2, v); }

/* system variables */
#define ETV_TIMER 0x400
#define PHYSTOP   0x42e
#define MEMBOT    0x432
#define MEMTOP    0x436
#define TIMR_MS   0x442
#define SSHIFTMD  0x44c
#define V_BAS_AD  0x44e
#define VBLSEM    0x452
#define NVBLS     0x454
#define VBLQUEUE  0x456
#define COLORPTR  0x45a
#define SCREENPT  0x45e
#define VBCLOCK   0x462
#define FRCLOCK   0x466
#define HZ_200    0x4ba
#define SYSBASE   0x4f2

/* fixed RAM areas we own */
#define VBLQ_AREA   0x0600   /* 8 longs */
#define KBDV_AREA   0x0640   /* Kbdvbase struct (9 longs) */
#define IOREC_AREA  0x0680   /* keyboard iorec + buffer */
#define KEYTBL_AREA 0x0700   /* 3 pointers + 3*128 bytes */
#define BPB_AREA    0x0900
#define LINEA_BASE  0x2000   /* line-A vars (negative offsets below) */
#define LINEA_FUNCS 0x2400
#define SSP_TOP     0x8000
#define BASEPAGE    0x10000
#define SCREEN0     0xF8000

/* ------------------------------------------------------------------ */
/* video                                                               */
static uint8_t  vbase_hi, vbase_mid;
static uint16_t palette[16];
static uint8_t  shifter_rez;
static uint32_t vcount;              /* video address counter */
static int      cur_line;
static uint32_t fb[ST_W * ST_H];
static uint32_t logbase;

static uint32_t pal_rgb(uint16_t c) {
    int r = (c >> 8) & 7, g = (c >> 4) & 7, b = c & 7;
    r = (r << 5) | (r << 2) | (r >> 1);
    g = (g << 5) | (g << 2) | (g >> 1);
    b = (b << 5) | (b << 2) | (b >> 1);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static void render_line(int y) {
    uint32_t pal[16];
    for (int i = 0; i < 16; i++) pal[i] = pal_rgb(palette[i]);
    uint32_t *out = fb + y * ST_W;
    uint32_t a = vcount;
    if (shifter_rez == 0) {
        for (int x = 0; x < 20; x++, a += 8) {
            uint16_t p0 = rd16(a), p1 = rd16(a + 2), p2 = rd16(a + 4), p3 = rd16(a + 6);
            for (int b = 15; b >= 0; b--) {
                int c = ((p0 >> b) & 1) | (((p1 >> b) & 1) << 1) | (((p2 >> b) & 1) << 2) | (((p3 >> b) & 1) << 3);
                *out++ = pal[c];
            }
        }
    } else { /* medium: show every other pixel */
        for (int x = 0; x < 40; x++, a += 4) {
            uint16_t p0 = rd16(a), p1 = rd16(a + 2);
            for (int b = 15; b >= 0; b -= 2) {
                int c = ((p0 >> b) & 1) | (((p1 >> b) & 1) << 1);
                *out++ = pal[c];
            }
        }
    }
    vcount += 160;
}
const uint32_t *st_framebuffer(void) { return fb; }

/* ------------------------------------------------------------------ */
/* MFP 68901                                                           */
static struct {
    uint8_t gpip, aer, ddr, iera, ierb, ipra, iprb, isra, isrb, imra, imrb, vr;
    uint8_t tcr[4];      /* A,B control; C,D derived from TCDCR */
    uint8_t tcdcr;
    uint8_t tdr[4];      /* reload values */
    int     tcnt[4];     /* current counter */
    double  pres[4];     /* prescale accumulator */
    uint8_t ucr, rsr, tsr, udr, scr;
} mfp;
static const int timer_ch[4] = { 13, 8, 5, 4 };
static const int prescale[8] = { 0, 4, 10, 16, 50, 64, 100, 200 };

static void mfp_set_pending(int ch) {
    if (ch >= 8) { if (mfp.iera & (1 << (ch - 8))) mfp.ipra |= 1 << (ch - 8); }
    else         { if (mfp.ierb & (1 << ch))       mfp.iprb |= 1 << ch; }
}
static int mfp_irq_channel(void) {
    uint16_t pend = ((mfp.ipra & mfp.imra) << 8) | (mfp.iprb & mfp.imrb);
    uint16_t isr  = (mfp.isra << 8) | mfp.isrb;
    for (int ch = 15; ch >= 0; ch--) {
        if ((mfp.vr & 8) && (isr & (1 << ch))) return -1;  /* blocked by in-service */
        if (pend & (1 << ch)) return ch;
    }
    return -1;
}

static int vbl_pending;
static void update_irq(void) {
    int lvl = 0;
    if (vbl_pending) lvl = 4;
    if (mfp_irq_channel() >= 0) lvl = 6;
    m68k_set_irq(lvl);
}

int st_int_ack(int level) {
    if (level == 6) {
        int ch = mfp_irq_channel();
        if (ch < 0) { update_irq(); return M68K_INT_ACK_SPURIOUS; }
        if (ch >= 8) { mfp.ipra &= ~(1 << (ch - 8)); if (mfp.vr & 8) mfp.isra |= 1 << (ch - 8); }
        else         { mfp.iprb &= ~(1 << ch);       if (mfp.vr & 8) mfp.isrb |= 1 << ch; }
        update_irq();
        return (mfp.vr & 0xF0) + ch;
    }
    if (level == 4) vbl_pending = 0;
    update_irq();
    return M68K_INT_ACK_AUTOVECTOR;
}

static void timer_tick(int t, int n) {
    while (n-- > 0) {
        if (--mfp.tcnt[t] <= 0) {
            mfp.tcnt[t] = mfp.tdr[t] ? mfp.tdr[t] : 256;
            mfp_set_pending(timer_ch[t]);
        }
    }
}
static int timer_mode(int t) {
    if (t == 0) return mfp.tcr[0] & 15;
    if (t == 1) return mfp.tcr[1] & 15;
    if (t == 2) return (mfp.tcdcr >> 4) & 7;
    return mfp.tcdcr & 7;
}
/* advance delay-mode timers by cpu cycles */
static void mfp_run(int cycles) {
    double mclk = cycles * (2457600.0 / CPU_HZ);
    for (int t = 0; t < 4; t++) {
        int m = timer_mode(t);
        if (m == 0 || m >= 8) continue;
        mfp.pres[t] += mclk;
        int p = prescale[m];
        int n = (int)(mfp.pres[t] / p);
        mfp.pres[t] -= n * p;
        timer_tick(t, n);
    }
}
static void mfp_hbl_event(void) {   /* Timer B event count on display line end */
    if (timer_mode(1) == 8) timer_tick(1, 1);
}

static uint8_t gpip_read(void);
static uint8_t mfp_read(int r) {
    switch (r) {
    case 0x01: return gpip_read();
    case 0x03: return mfp.aer;   case 0x05: return mfp.ddr;
    case 0x07: return mfp.iera;  case 0x09: return mfp.ierb;
    case 0x0B: return mfp.ipra;  case 0x0D: return mfp.iprb;
    case 0x0F: return mfp.isra;  case 0x11: return mfp.isrb;
    case 0x13: return mfp.imra;  case 0x15: return mfp.imrb;
    case 0x17: return mfp.vr;
    case 0x19: return mfp.tcr[0]; case 0x1B: return mfp.tcr[1];
    case 0x1D: return mfp.tcdcr;
    case 0x1F: return mfp.tcnt[0] & 0xFF; case 0x21: return mfp.tcnt[1] & 0xFF;
    case 0x23: return mfp.tcnt[2] & 0xFF; case 0x25: return mfp.tcnt[3] & 0xFF;
    case 0x2D: return 0x80; /* TSR buffer empty */
    }
    return 0;
}
static void mfp_write(int r, uint8_t v) {
    switch (r) {
    case 0x01: mfp.gpip = v; break; case 0x03: mfp.aer = v; break; case 0x05: mfp.ddr = v; break;
    case 0x07: mfp.iera = v; mfp.ipra &= v; break;
    case 0x09: mfp.ierb = v; mfp.iprb &= v; break;
    case 0x0B: mfp.ipra &= v; break; case 0x0D: mfp.iprb &= v; break;
    case 0x0F: mfp.isra &= v; break; case 0x11: mfp.isrb &= v; break;
    case 0x13: mfp.imra = v; break; case 0x15: mfp.imrb = v; break;
    case 0x17: mfp.vr = v; break;
    case 0x19: if ((v & 15) && !(mfp.tcr[0] & 15)) mfp.pres[0] = 0; mfp.tcr[0] = v & 0x1F; break;
    case 0x1B: if ((v & 15) && !(mfp.tcr[1] & 15)) mfp.pres[1] = 0; mfp.tcr[1] = v & 0x1F; break;
    case 0x1D: mfp.tcdcr = v & 0x77; break;
    case 0x1F: case 0x21: case 0x23: case 0x25: {
        int t = (r - 0x1F) / 2;
        mfp.tdr[t] = v;
        if (timer_mode(t) == 0) mfp.tcnt[t] = v ? v : 256;
        break; }
    }
    update_irq();
}

/* ------------------------------------------------------------------ */
/* IKBD + keyboard ACIA                                                */
static uint8_t  kq[256]; static int kq_h, kq_t;      /* bytes from IKBD to CPU */
static uint8_t  acia_ctrl = 0x96, acia_rx; static int acia_full;
static uint8_t  ikbd_cmd[8]; static int ikbd_cmd_len, ikbd_cmd_need;
static int      joy_event_mode = 0;                   /* 0x14 */
static int      joy_interrogate = 0;                  /* 0x15 */
static int      mouse_enabled = 1;
static uint8_t  joy_state[2];

static void kq_push(uint8_t b) { int n = (kq_h + 1) & 255; if (n != kq_t) { kq[kq_h] = b; kq_h = n; } }
static int  kq_empty(void) { return kq_h == kq_t; }

static void acia_update(void) {
    if (!acia_full && !kq_empty()) { acia_rx = kq[kq_t]; kq_t = (kq_t + 1) & 255; acia_full = 1; }
    if (acia_full && (acia_ctrl & 0x80)) mfp_set_pending(6);
    update_irq();
}

static void ikbd_exec(void) {
    uint8_t c = ikbd_cmd[0];
    logf_(2, "IKBD cmd %02x\n", c);
    switch (c) {
    case 0x80: if (ikbd_cmd[1] == 1) { joy_event_mode = 0; joy_interrogate = 0; mouse_enabled = 1; kq_push(0xF1); } break;
    case 0x12: mouse_enabled = 0; break;
    case 0x08: case 0x09: case 0x0A: mouse_enabled = 1; break;
    case 0x14: joy_event_mode = 1; joy_interrogate = 0; mouse_enabled = 0; break;
    case 0x15: joy_interrogate = 1; joy_event_mode = 0; break;
    case 0x16: kq_push(0xFD); kq_push(joy_state[0]); kq_push(joy_state[1]); break;
    case 0x1A: joy_event_mode = 0; joy_interrogate = 0; break;
    default: break;
    }
}
static int ikbd_cmd_size(uint8_t c) {
    switch (c) {
    case 0x07: return 2; case 0x08: return 1; case 0x09: return 5; case 0x0A: return 3;
    case 0x0B: return 3; case 0x0C: return 3; case 0x0D: return 1; case 0x0E: return 6;
    case 0x0F: case 0x10: case 0x11: case 0x12: case 0x13: return 1;
    case 0x14: case 0x15: case 0x16: case 0x1A: case 0x1B: return 1;
    case 0x17: return 2; case 0x18: case 0x19: return 7; case 0x1C: return 1;
    case 0x20: return 4; case 0x21: return 3; case 0x22: return 3;
    case 0x80: return 2;
    }
    return 1;
}
static void ikbd_write(uint8_t b) {
    if (ikbd_cmd_len == 0) ikbd_cmd_need = ikbd_cmd_size(b);
    ikbd_cmd[ikbd_cmd_len++] = b;
    if (ikbd_cmd_len >= ikbd_cmd_need || ikbd_cmd_len >= 8) { ikbd_exec(); ikbd_cmd_len = 0; }
    acia_update();
}

void st_key(int sc, int down) { kq_push(down ? sc : (sc | 0x80)); acia_update(); }
void st_joy(int port, uint8_t bits) {
    port &= 1;
    if (joy_state[port] == bits) return;
    joy_state[port] = bits;
    if (joy_event_mode) { kq_push(0xFE + port); kq_push(bits); acia_update(); }
    else if (!joy_interrogate && port == 1) { kq_push(0xFF); kq_push(bits); acia_update(); }
}

/* host-side TOS keyboard state (for Bconin and the ACIA HLE) */
static uint32_t keybuf[64]; static int kb_h, kb_t;
static uint8_t  pkt[8]; static int pkt_len, pkt_need, pkt_type;
static int      shift_state;

#define KEYMAP_LEN 58
static const char *keymap_lo =
    "\0\0331234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0\0\0 ";
static const char *keymap_hi =
    "\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0\0\0 ";

/* ------------------------------------------------------------------ */
/* YM2149 PSG                                                          */
static uint8_t psg_sel, psg[16];
static struct {
    uint32_t tone_cnt[3]; int tone_out[3];
    uint32_t noise_cnt; uint32_t noise_lfsr; int noise_out;
    uint32_t env_cnt; int env_step; int env_hold; int env_vol;
    double frac;
} ym = { .noise_lfsr = 1 };
static uint32_t dosound_ptr; static int dosound_delay; static uint8_t dosound_temp;

static uint8_t syn[16];
static struct { uint32_t pos; uint8_t r, v; } wlog[4096]; static int wlog_n;
static int cur_line_g;
static void psg_write_reg(int r, uint8_t v) {
    r &= 15; psg[r] = v; static int psglog = -1; if (psglog < 0) psglog = getenv("PSGLOG") != NULL; if (psglog) fprintf(stderr, "PSG %d=%02x line %d\n", r, v, cur_line_g);
    if (wlog_n < 4096) {
        uint32_t cyc = cur_line_g * 512 + m68k_cycles_run();
        wlog[wlog_n].pos = cyc; wlog[wlog_n].r = r; wlog[wlog_n].v = v; wlog_n++;
    }
}
static void syn_write(int r, uint8_t v) {
    syn[r] = v;
    if (r == 13) { ym.env_step = 0; ym.env_hold = 0; ym.env_cnt = 0; }
}
static const double vol_tab[16] = {
    0.0, 0.0106, 0.0150, 0.0222, 0.0320, 0.0466, 0.0665, 0.0970,
    0.1390, 0.1940, 0.2900, 0.3900, 0.5000, 0.6300, 0.7900, 1.0 };

static void env_update_vol(void) {
    int shape = syn[13] & 15, s = ym.env_step;  /* s: 0..31 within cycle, >=32 means after first cycle */
    int attack = (shape & 4) != 0;
    int v;
    if (s < 32) v = attack ? (s >> 1) : 15 - (s >> 1);
    else {
        int cont = shape & 8, alt = shape & 2, hold = shape & 1;
        if (!cont) v = 0;
        else if (hold) v = (attack ^ (alt ? 1 : 0)) ? 15 : 0;
        else {
            int cyc = s >> 5; int ss = s & 31; int a = attack;
            if (alt && (cyc & 1)) a = !a;
            v = a ? (ss >> 1) : 15 - (ss >> 1);
        }
    }
    ym.env_vol = v;
}

void st_audio(int16_t *out, int samples, int rate) {
    int wi = 0; const double frame_cyc = 313.0 * 512.0;
    const double clk = 2000000.0 / 8.0;  /* tone counter clock */
    double step = clk / rate;
    for (int i = 0; i < samples; i++) {
        while (wi < wlog_n && wlog[wi].pos <= (uint32_t)(i * frame_cyc / samples)) { syn_write(wlog[wi].r, wlog[wi].v); wi++; }
        double acc = 0; int sub = 4; double st = step / sub;
        for (int k = 0; k < sub; k++) {
            ym.frac += st;
            while (ym.frac >= 1.0) {
                ym.frac -= 1.0;
                for (int c = 0; c < 3; c++) {
                    uint32_t per = (syn[c * 2] | ((syn[c * 2 + 1] & 15) << 8)); if (!per) per = 1;
                    if (++ym.tone_cnt[c] >= per) { ym.tone_cnt[c] = 0; ym.tone_out[c] ^= 1; }
                }
                uint32_t np = (syn[6] & 31) * 2; if (!np) np = 2;
                if (++ym.noise_cnt >= np) {
                    ym.noise_cnt = 0;
                    uint32_t bit = ((ym.noise_lfsr) ^ (ym.noise_lfsr >> 3)) & 1;
                    ym.noise_lfsr = (ym.noise_lfsr >> 1) | (bit << 16);
                    ym.noise_out = ym.noise_lfsr & 1;
                }
                uint32_t ep = syn[11] | (syn[12] << 8); if (!ep) ep = 1;
                if (++ym.env_cnt >= ep) {
                    ym.env_cnt = 0;
                    int shape = syn[13] & 15;
                    if (ym.env_step < 32 || ((shape & 8) && !(shape & 1))) ym.env_step++;
                    if (ym.env_step >= 64 && !(shape & 1)) ym.env_step = 32;
                    env_update_vol();
                }
            }
            for (int c = 0; c < 3; c++) {
                int tone_dis = (syn[7] >> c) & 1, noise_dis = (syn[7] >> (c + 3)) & 1;
                int on = (tone_dis | ym.tone_out[c]) & (noise_dis | ym.noise_out);
                int vr = syn[8 + c]; int vol = (vr & 16) ? ym.env_vol : (vr & 15);
                if (on) acc += vol_tab[vol];
            }
        }
        double s = acc / sub / 3.0;
        out[i] = (int16_t)(s * 20000.0);
    }
    while (wi < wlog_n) { syn_write(wlog[wi].r, wlog[wi].v); wi++; }
    wlog_n = 0;
}

static void dosound_tick(void) {
    if (!dosound_ptr) return;
    if (dosound_delay) { dosound_delay--; return; }
    for (int guard = 0; guard < 256; guard++) {
        uint8_t c = rd8(dosound_ptr++);
        if (c < 0x80) { psg_write_reg(c, rd8(dosound_ptr++)); }
        else if (c == 0x80) { dosound_temp = rd8(dosound_ptr++); }
        else if (c == 0x81) {
            uint8_t reg = rd8(dosound_ptr), inc = rd8(dosound_ptr + 1), end = rd8(dosound_ptr + 2);
            psg_write_reg(reg, dosound_temp);
            dosound_temp += inc;
            if (dosound_temp == end) dosound_ptr += 3; else dosound_ptr--;  /* repeat next tick */
            return;
        } else {
            uint8_t d = rd8(dosound_ptr++);
            if (d == 0) dosound_ptr = 0; else dosound_delay = d - 1;
            return;
        }
    }
}


static uint8_t *slurp(const char *p, long *len) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); *len = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(*len); if (fread(d, 1, *len, f) != (size_t)*len) { free(d); fclose(f); return NULL; }
    fclose(f); return d;
}
static int load_st(uint8_t *d, long n) {
    int spt = d[24] | d[25] << 8, sides = d[26] | d[27] << 8;
    if (spt < 8 || spt > 11) spt = 9;
    if (sides != 1 && sides != 2) sides = (n > 400000) ? 2 : 1;
    disk_spt = spt; disk_sides = sides;
    int ntr = n / (512 * spt * sides);
    for (int t = 0; t < ntr && t < 86; t++) for (int s = 0; s < sides; s++) {
        dtrack_t *tr = &dtracks[t][s]; tr->nsec = spt;
        for (int i = 0; i < spt; i++) {
            dsec_t *q = &tr->sec[i]; q->num = i + 1; q->idtrk = t; q->idside = s; q->fdc = 0; q->size = 512;
            q->data = d + ((long)(t * sides + s) * spt + i) * 512;
        }
    }
    return 0;
}
#define LE16(p) ((p)[0] | (p)[1] << 8)
#define LE32(p) ((uint32_t)(p)[0] | (p)[1] << 8 | (p)[2] << 16 | (uint32_t)(p)[3] << 24)
static int load_stx(uint8_t *d, long n) {
    int ntr = d[10]; long pos = 16; int maxside = 0;
    for (int t = 0; t < ntr && pos + 16 <= n; t++) {
        uint8_t *h = d + pos;
        uint32_t rec = LE32(h), fuzzy = LE32(h + 4); int nsec = LE16(h + 8), flags = LE16(h + 10);
        int tnum = h[14], cyl = tnum & 0x7F, side = tnum >> 7;
        if (cyl >= 86) { pos += rec; continue; }
        if (side) maxside = 1;
        dtrack_t *tr = &dtracks[cyl][side];
        uint8_t *base = h + 16;
        if (flags & 1) {
            uint8_t *da = base + nsec * 16 + fuzzy;
            if (flags & 0x40) {
                uint8_t *ti = da; if (flags & 0x80) ti += 2;
                int sz = LE16(ti);
                tr->image = ti + 2; tr->image_len = sz;
            }
            for (int i = 0; i < nsec && i < 32; i++) {
                uint8_t *sd = base + i * 16;
                dsec_t *q = &tr->sec[i];
                q->data = da + LE32(sd); q->idtrk = sd[8]; q->idside = sd[9]; q->num = sd[10];
                q->size = 128 << (sd[11] & 3); q->fdc = sd[14];
            }
            /* track image must not run into the sector data */
            if (tr->image && nsec) {
                uint32_t mn = 0xFFFFFFFF;
                for (int i = 0; i < nsec && i < 32; i++) { uint32_t o = LE32(base + i * 16); if (o < mn) mn = o; }
                long lim = (long)(da + mn - tr->image); if (lim >= 0 && tr->image_len > lim) tr->image_len = lim;
            }
            tr->nsec = nsec < 32 ? nsec : 32;
        } else {
            tr->nsec = nsec < 32 ? nsec : 32;
            for (int i = 0; i < tr->nsec; i++) {
                dsec_t *q = &tr->sec[i]; q->num = i + 1; q->idtrk = cyl; q->idside = side; q->fdc = 0; q->size = 512;
                q->data = base + i * 512;
            }
        }
        pos += rec;
    }
    disk_sides = maxside + 1;
    if (dtracks[0][0].nsec) { dsec_t *b = &dtracks[0][0].sec[0];
        for (int i = 0; i < dtracks[0][0].nsec; i++) if (dtracks[0][0].sec[i].num == 1) b = &dtracks[0][0].sec[i];
        int spt = b->data[24] | b->data[25] << 8; if (spt >= 8 && spt <= 11) disk_spt = spt; }
    return 0;
}
static int disk_open(const char *path) {
    long n; uint8_t *d = slurp(path, &n);
    if (!d || n < 512) return -1;
    memset(dtracks, 0, sizeof dtracks);
    if (!memcmp(d, "RSY", 4)) load_stx(d, n); else load_st(d, n);
    disk_loaded = 1;
    logf_(1, "disk: %s spt=%d sides=%d\n", path, disk_spt, disk_sides);
    return 0;
}
static dsec_t *disk_find(int trk, int side, int num, int idtrk) {
    if (trk < 0 || trk >= 86 || side < 0 || side > 1) return NULL;
    dtrack_t *tr = &dtracks[trk][side];
    for (int i = 0; i < tr->nsec; i++)
        if (tr->sec[i].num == num && (idtrk < 0 || tr->sec[i].idtrk == idtrk)) return &tr->sec[i];
    return NULL;
}
/* returns TOS error code */
static int disk_read(int trk, int side, int num, uint32_t buf) {
    dsec_t *q = disk_find(trk, side, num, -1);
    if (!q) return -8;
    for (int i = 0; i < 512; i++) wr8(buf + i, i < q->size ? q->data[i] : 0);
    /* Time Bandit's track-2 key sector carries a deliberate bad data CRC that the
     * game expects TOS to read without error; report success for data CRC flags. */
    return 0;
}

/* Build a linear sector image from the loaded disk and copy its root-directory
 * files into dir. *.PRG / *.TOS are always refreshed; other files only if missing. */
int st_extract_files(const char *img, const char *dir, char *names, size_t nlen) {
    if (disk_open(img)) return -1;
    int ntr = 0; for (int t = 0; t < 86; t++) if (dtracks[t][0].nsec) ntr = t + 1;
    long n = (long)ntr * disk_sides * disk_spt * 512;
    uint8_t *d = calloc(1, n ? n : 512);
    for (int t = 0; t < ntr; t++) for (int s = 0; s < disk_sides; s++) for (int k = 1; k <= disk_spt; k++) {
        dsec_t *q = disk_find(t, s, k, -1);
        if (q) memcpy(d + ((long)(t * disk_sides + s) * disk_spt + k - 1) * 512, q->data, q->size < 512 ? q->size : 512);
    }
    int bps = d[11] | d[12] << 8, spc = d[13], res = d[14] | d[15] << 8, nf = d[16];
    int ndir = d[17] | d[18] << 8, spf = d[22] | d[23] << 8;
    if (names) names[0] = 0;
    if (bps != 512 || !spc || !nf) { free(d); return -1; }
    uint8_t *fat = d + res * bps;
    long root = (long)(res + nf * spf) * bps, data = root + ndir * 32;
    for (int i = 0; i < ndir && root + i * 32 + 32 <= n; i++) {
        uint8_t *e = d + root + i * 32;
        if (e[0] == 0) break;
        if (e[0] == 0xE5 || (e[11] & 0x18)) continue;
        char nm[13]; int k = 0;
        for (int j = 0; j < 8 && e[j] != ' '; j++) nm[k++] = e[j];
        if (e[8] != ' ') { nm[k++] = '.'; for (int j = 8; j < 11 && e[j] != ' '; j++) nm[k++] = e[j]; }
        nm[k] = 0;
        if (names && strlen(names) + k + 2 < nlen) { strcat(names, nm); strcat(names, ","); }
        char out[1200]; snprintf(out, sizeof out, "%s/%s", dir, nm);
        int prog = k > 4 && (!strcasecmp(nm + k - 4, ".PRG") || !strcasecmp(nm + k - 4, ".TOS"));
        FILE *chk = fopen(out, "rb");
        if (chk) { fclose(chk); if (!prog) continue; }
        unsigned size = e[28] | e[29] << 8 | e[30] << 16 | (unsigned)e[31] << 24;
        int cl = e[26] | e[27] << 8;
        FILE *o = fopen(out, "wb"); if (!o) continue;
        unsigned left = size;
        while (cl >= 2 && cl < 0xFF8 && left) {
            long off = data + (long)(cl - 2) * spc * bps;
            unsigned chunk = spc * bps; if (chunk > left) chunk = left;
            if (off + chunk > n) break;
            fwrite(d + off, 1, chunk, o); left -= chunk;
            int o3 = cl * 3 / 2; int v = fat[o3] | fat[o3 + 1] << 8;
            cl = (cl & 1) ? v >> 4 : v & 0xFFF;
        }
        fclose(o);
    }
    free(d); return 0;
}

/* ---- WD1772 + DMA ---- */
static struct {
    uint8_t cmd, status, track, sector, data, head, irq, busy_type;
    int delay; int dir; int dma_acc;
    uint16_t mode; uint8_t mode_hi; uint32_t addr; uint16_t count; uint8_t dma_status;
} fdc = { .dma_status = 1 };

static int fdc_side(void) { return (psg[14] & 1) ? 0 : 1; }
static void fdc_raise(void) { fdc.irq = 1; mfp_set_pending(7); update_irq(); }
static void dma_put(uint8_t b) {
    if (fdc.count == 0) return;
    wr8(fdc.addr, b); fdc.addr++;
    if (((fdc.addr) & 511) == 0) { /* count by 512-byte blocks moved */ }
}
static void dma_block(const uint8_t *p, int len) {
    for (int i = 0; i < len; i++) {
        if (fdc.count == 0) break;
        wr8(fdc.addr++, p[i]);
        if (++fdc.dma_acc >= 512) { fdc.dma_acc = 0; fdc.count--; }
    }
}
static void fdc_complete(void) {
    uint8_t c = fdc.cmd; int side = fdc_side();
    switch (c >> 4) {
    case 0x8: case 0x9: {           /* read sector(s) */
        uint8_t st = 0x80;
        for (;;) {
            dsec_t *q = disk_find(fdc.head, side, fdc.sector, fdc.track);
            if (!q) { st |= 0x10; break; }
            if (fdc.count) dma_block(q->data, q->size);
            if (q->fdc & 0x08) { st |= 0x08; break; }
            if (!(c & 0x10)) break;
            fdc.sector++;
            if (!disk_find(fdc.head, side, fdc.sector, fdc.track)) { st |= 0x10; break; }
        }
        fdc.status = st; break; }
    case 0xC: {                      /* read address */
        dtrack_t *tr = &dtracks[fdc.head < 86 ? fdc.head : 85][side];
        if (!tr->nsec) { fdc.status = 0x90; break; }
        dsec_t *q = &tr->sec[0];
        uint8_t id[6] = { q->idtrk, q->idside, q->num, (uint8_t)(q->size == 1024 ? 3 : q->size == 256 ? 1 : q->size == 128 ? 0 : 2), 0, 0 };
        dma_block(id, 6); fdc.sector = q->idtrk; fdc.status = 0x80; break; }
    case 0xE: {                      /* read track */
        dtrack_t *tr = &dtracks[fdc.head < 86 ? fdc.head : 85][side];
        if (tr->image) dma_block(tr->image, tr->image_len);
        else {                       /* synthesize a standard track */
            static uint8_t buf[7000]; int k = 0;
            #define PUT(v,n) for (int _i = 0; _i < (n) && k < 6250; _i++) buf[k++] = (v)
            PUT(0x4E, 60);
            for (int i = 0; i < tr->nsec && k < 6000; i++) {
                dsec_t *q = &tr->sec[i];
                PUT(0x00, 12); PUT(0xA1, 3); PUT(0xFE, 1); PUT(q->idtrk, 1); PUT(q->idside, 1); PUT(q->num, 1); PUT(2, 1);
                PUT(0x00, 2); PUT(0x4E, 22); PUT(0x00, 12); PUT(0xA1, 3); PUT(0xFB, 1);
                for (int j = 0; j < q->size && k < 6250; j++) buf[k++] = q->data[j];
                PUT(0x00, 2); PUT(0x4E, 40);
            }
            PUT(0x4E, 6250 - k);
            dma_block(buf, k);
        }
        fdc.status = 0x80; break; }
    default: break;
    }
    fdc.busy_type = 0;
    fdc_raise();
}
static void fdc_command(uint8_t c) {
    fdc.irq = 0;
    if ((c & 0xF0) == 0xD0) {        /* force interrupt */
        fdc.delay = 0; fdc.busy_type = 0;
        fdc.status = 0x80 | (fdc.head == 0 ? 0x04 : 0);
        if (c & 0x0F) fdc_raise();
        return;
    }
    fdc.cmd = c;
    logf_(2, "FDC cmd %02x trk=%d sec=%d head=%d side=%d dma=%06x cnt=%d\n", c, fdc.track, fdc.sector, fdc.head, fdc_side(), fdc.addr, fdc.count);
    if (!(c & 0x80)) {               /* type I */
        int t = c >> 4;
        if (t == 0) { fdc.head = 0; fdc.track = 0; }
        else if (t == 1) { fdc.head = fdc.data; fdc.track = fdc.data; }
        else {
            if (t >= 4 && t <= 5) fdc.dir = 1; else if (t >= 6) fdc.dir = -1;
            int nh = fdc.head + fdc.dir; if (nh < 0) nh = 0; if (nh > 85) nh = 85; fdc.head = nh;
            if (c & 0x10) fdc.track += fdc.dir;
        }
        fdc.status = 0xA0 | (fdc.head == 0 ? 0x04 : 0);
        fdc.busy_type = 1; fdc.delay = 3;
        return;
    }
    if ((c & 0xE0) == 0xA0 || (c & 0xF0) == 0xF0) {   /* writes: report write protect */
        fdc.status = 0xC0; fdc.busy_type = 0; fdc_raise(); return;
    }
    fdc.status = 0x81;               /* busy */
    fdc.busy_type = 2;
    fdc.delay = ((c & 0xF0) == 0xE0) ? 40 : 8;
}
static void fdc_tick(void) {
    if (!fdc.delay) return;
    if (--fdc.delay) return;
    if (fdc.busy_type == 1) { fdc.busy_type = 0; fdc_raise(); }
    else fdc_complete();
}
static uint8_t fdc_reg_read(void) {
    switch ((fdc.mode >> 1) & 3) {
    case 0: fdc.irq = 0; return fdc.status | (fdc.head == 0 && !(fdc.cmd & 0x80) ? 0x04 : 0);
    case 1: return fdc.track;
    case 2: return fdc.sector;
    default: return fdc.data;
    }
}
static void fdc_reg_write(uint8_t v) {
    if (fdc.mode & 0x10) { fdc.count = v; return; }
    switch ((fdc.mode >> 1) & 3) {
    case 0: fdc_command(v); break;
    case 1: fdc.track = v; break;
    case 2: fdc.sector = v; break;
    default: fdc.data = v; break;
    }
}

static uint8_t gpip_read(void) {   /* bit7 colour monitor, bit5 FDC irq (low), bit4 ACIA irq (low) */
    return (mfp.gpip & ~0x30) | (fdc.irq ? 0 : 0x20) | (acia_full ? 0 : 0x10) | 0x80;
}
/* ------------------------------------------------------------------ */
/* I/O space                                                           */
static uint8_t io_read8(uint32_t a) {
    if (a >= 0xFFFA00 && a < 0xFFFA40) return mfp_read(a & 0x3F);
    if (a >= 0xFF8240 && a < 0xFF8260) {
        uint16_t c = palette[(a - 0xFF8240) >> 1];
        return (a & 1) ? (c & 0xFF) : (c >> 8);
    }
    switch (a) {
    case 0xFF8001: return 0x05;
    case 0xFF8201: return vbase_hi;
    case 0xFF8203: return vbase_mid;
    case 0xFF8205: return vcount >> 16;
    case 0xFF8207: return vcount >> 8;
    case 0xFF8209: return vcount;
    case 0xFF820A: return 0x02;
    case 0xFF8260: return shifter_rez;
    case 0xFF8604: return 0;
    case 0xFF8605: return fdc_reg_read();
    case 0xFF8606: return 0;
    case 0xFF8607: return (fdc.dma_status & 1) | (fdc.count ? 2 : 0);
    case 0xFF8609: return fdc.addr >> 16;
    case 0xFF860B: return fdc.addr >> 8;
    case 0xFF860D: return fdc.addr;
    case 0xFFFC00: return (acia_full ? 0x81 : 0) | 0x02;
    case 0xFFFC02: { uint8_t v = acia_rx; acia_full = 0; acia_update(); return v; }
    case 0xFFFC04: return 0x02;
    case 0xFFFC06: return 0;
    }
    if ((a & 0xFFFF00) == 0xFF8800) {
        if ((a & 3) == 0) return psg_sel < 16 ? psg[psg_sel] : 0xFF;
        return 0xFF;
    }
    logf_(2, "IO read %06x pc=%06x\n", a, m68k_get_reg(NULL, M68K_REG_PPC));
    return 0xFF;
}
static void io_write8(uint32_t a, uint8_t v) {
    if (a >= 0xFFFA00 && a < 0xFFFA40) { mfp_write(a & 0x3F, v); return; }
    if (a >= 0xFF8240 && a < 0xFF8260) {
        int i = (a - 0xFF8240) >> 1;
        if (a & 1) palette[i] = (palette[i] & 0xFF00) | v;
        else       palette[i] = (palette[i] & 0x00FF) | (v << 8);
        palette[i] &= 0x777;
        return;
    }
    switch (a) {
    case 0xFF8001: return;
    case 0xFF8201: vbase_hi = v; return;
    case 0xFF8203: vbase_mid = v; return;
    case 0xFF820A: return;
    case 0xFF8260: shifter_rez = v & 3; return;
    case 0xFF8604: return;
    case 0xFF8605: fdc_reg_write(v); return;
    case 0xFF8606: fdc.mode_hi = v; return;
    case 0xFF8607: { uint16_t nm = (fdc.mode_hi << 8) | v;
        if ((nm ^ fdc.mode) & 0x100) { fdc.count = 0; fdc.dma_status = 1; }
        fdc.mode = nm; return; }
    case 0xFF8609: fdc.addr = (fdc.addr & 0x00FFFF) | (v & 0x3F) << 16; return;
    case 0xFF860B: fdc.addr = (fdc.addr & 0xFF00FF) | v << 8; return;
    case 0xFF860D: fdc.addr = (fdc.addr & 0xFFFF00) | (v & 0xFE); return;
    case 0xFFFC00: acia_ctrl = v; acia_update(); return;
    case 0xFFFC02: ikbd_write(v); return;
    case 0xFFFC04: case 0xFFFC06: return;
    }
    if ((a & 0xFFFF00) == 0xFF8800) {
        if ((a & 3) == 0) psg_sel = v & 15;
        else if ((a & 3) == 2) psg_write_reg(psg_sel, v);
        return;
    }
    logf_(2, "IO write %06x = %02x pc=%06x\n", a, v, m68k_get_reg(NULL, M68K_REG_PPC));
}

/* ------------------------------------------------------------------ */
/* Musashi memory interface                                            */
unsigned int m68k_read_memory_8(unsigned int a) {
    a &= 0xFFFFFF;
    if (a < RAM_SIZE) return ram[a];
    if (a >= ROM_BASE && a < ROM_BASE + ROM_SIZE) return rom[a - ROM_BASE];
    if (a >= 0xFF8000) return io_read8(a);
    return 0xFF;
}
unsigned int m68k_read_memory_16(unsigned int a) {
    a &= 0xFFFFFF;
    if (a < RAM_SIZE - 1) return (ram[a] << 8) | ram[a + 1];
    return (m68k_read_memory_8(a) << 8) | m68k_read_memory_8(a + 1);
}
unsigned int m68k_read_memory_32(unsigned int a) {
    return (m68k_read_memory_16(a) << 16) | m68k_read_memory_16(a + 2);
}
static uint32_t wpage[4096]; static int wtrack = -1;
static uint32_t trace_ring[64]; static int trace_i;
long frame_no_g(void);
static uint32_t wpc_lo, wpc_hi; static int wpc_on = -1;
#define WPC_N 4096
static uint32_t wpc_pc[WPC_N], wpc_cnt[WPC_N];
static uint32_t watch_lo = 1, watch_hi = 0; static int watch_init, watch_n;
static void note_write(uint32_t a) {
    if (!watch_init) { watch_init = 1; if (getenv("WATCH")) { watch_lo = strtoul(getenv("WATCH"), 0, 16); watch_hi = watch_lo + (getenv("WATCHLEN") ? atoi(getenv("WATCHLEN")) : 2); } }
    if (a >= watch_lo && a < watch_hi && watch_n < 6 && frame_no_g() > (getenv("WATCHFROM") ? atol(getenv("WATCHFROM")) : 200)) {
        watch_n++;
        fprintf(stderr, "WATCH write %06x by pc=%06x frame=%ld A0=%06x A1=%06x A5=%06x A6=%06x D0=%08x\n", a, m68k_get_reg(NULL, M68K_REG_PPC), frame_no_g(),
            m68k_get_reg(NULL, M68K_REG_A0), m68k_get_reg(NULL, M68K_REG_A1), m68k_get_reg(NULL, M68K_REG_A5), m68k_get_reg(NULL, M68K_REG_A6), m68k_get_reg(NULL, M68K_REG_D0));
        fprintf(stderr, "   last PCs:"); for (int i = 0; i < 16; i++) fprintf(stderr, " %06x", trace_ring[(trace_i - 16 + i) & 63]); fprintf(stderr, "\n");
    }
    if (wtrack < 0) wtrack = getenv("WTRACK") != NULL;
    if (wtrack && a < RAM_SIZE) wpage[a >> 12]++;
    if (wpc_on < 0) { wpc_on = getenv("WPCLO") != NULL; if (wpc_on) { wpc_lo = strtoul(getenv("WPCLO"), 0, 16); wpc_hi = strtoul(getenv("WPCHI"), 0, 16); } }
    if (wpc_on && a >= wpc_lo && a < wpc_hi) {
        uint32_t pc = m68k_get_reg(NULL, M68K_REG_PPC); int h = (pc * 2654435761u >> 20) & (WPC_N - 1);
        for (int k = 0; k < WPC_N; k++, h = (h + 1) & (WPC_N - 1)) {
            if (wpc_pc[h] == pc || !wpc_cnt[h]) { wpc_pc[h] = pc; wpc_cnt[h]++; break; }
        }
    }
}
void st_dump_wpc(void) {
    for (int i = 0; i < WPC_N; i++) if (wpc_cnt[i] > 200) fprintf(stderr, "wpc %06x %u\n", wpc_pc[i], wpc_cnt[i]);
}
void st_dump_wpages(void) {
    for (int i = 0; i < 256; i++) if (wpage[i]) fprintf(stderr, "page %05x: %u\n", i << 12, wpage[i]);
}
void m68k_write_memory_8(unsigned int a, unsigned int v) {
    a &= 0xFFFFFF; note_write(a);
    if (a < RAM_SIZE) { ram[a] = v; return; }
    if (a >= 0xFF8000) io_write8(a, v);
}
void m68k_write_memory_16(unsigned int a, unsigned int v) {
    a &= 0xFFFFFF; note_write(a);
    if (a < RAM_SIZE - 1) { ram[a] = v >> 8; ram[a + 1] = v; return; }
    m68k_write_memory_8(a, v >> 8); m68k_write_memory_8(a + 1, v);
}
void m68k_write_memory_32(unsigned int a, unsigned int v) {
    m68k_write_memory_16(a, v >> 16); m68k_write_memory_16(a + 2, v);
}
unsigned int m68k_read_disassembler_8(unsigned int a)  { return m68k_read_memory_8(a); }
unsigned int m68k_read_disassembler_16(unsigned int a) { return m68k_read_memory_16(a); }
unsigned int m68k_read_disassembler_32(unsigned int a) { return m68k_read_memory_32(a); }

/* ------------------------------------------------------------------ */
/* GEMDOS file handles                                                 */
#define MAXF 16
typedef struct { int used; char path[600]; uint8_t *data; uint32_t len, cap, pos; uint8_t writable, dirty; } vfile_t;
static vfile_t vf[MAXF];
static void vf_flush(vfile_t *v) {
    if (!v->dirty) return;
    FILE *f = fopen(v->path, "wb");
    if (f) { if (v->len) fwrite(v->data, 1, v->len, f); fclose(f); }
    v->dirty = 0;
}
static void vf_free(vfile_t *v) { free(v->data); memset(v, 0, sizeof *v); }
static void vf_reserve(vfile_t *v, uint32_t n) {
    if (n <= v->cap) return;
    uint32_t c = v->cap ? v->cap : 1024; while (c < n) c *= 2;
    v->data = realloc(v->data, c); v->cap = c;
}
static uint32_t heap_ptr, heap_end;
static uint32_t dta = BASEPAGE + 0x80;
static uint32_t text_base;

static char alias_name[32], alias_path[1024];
void st_set_file_alias(const char *atari_name, const char *path) {
    snprintf(alias_name, sizeof alias_name, "%s", atari_name ? atari_name : "");
    snprintf(alias_path, sizeof alias_path, "%s", path ? path : "");
}
static void host_path(uint32_t gaddr, char *out, size_t n) {
    char name[256]; int i = 0;
    while (i < 255) { char c = rd8(gaddr + i); if (!c) break; name[i++] = c; }
    name[i] = 0;
    const char *p = name;
    if (p[0] && p[1] == ':') p += 2;
    while (*p == '\\' || *p == '/') p++;
    char clean[256]; int j = 0;
    for (; *p && j < 255; p++) clean[j++] = (*p == '\\') ? '/' : toupper((unsigned char)*p);
    clean[j] = 0;
    if (alias_name[0] && !strcasecmp(clean, alias_name)) { snprintf(out, n, "%s", alias_path); return; }
    snprintf(out, n, "%s/%s", data_dir, clean);
}

static uint32_t args_ptr(void) {
    uint32_t ssp = m68k_get_reg(NULL, M68K_REG_A7);
    uint16_t sr = rd16(ssp);
    return (sr & 0x2000) ? ssp + 6 : m68k_get_reg(NULL, M68K_REG_USP);
}

static void set_d0(uint32_t v) { m68k_set_reg(M68K_REG_D0, v); }

static uint32_t next_pc;   /* hook result */
static int call_done;      /* set when a host-initiated call returns */
static int ov_request;     /* game is about to draw its views (own-view hook) */

static void gemdos(void) {
    uint32_t a = args_ptr();
    uint16_t fn = rd16(a);
    char path[600];
    logf_(2, "GEMDOS %02x\n", fn);
    switch (fn) {
    case 0x00: quit_flag = 1; logf_(1, "Pterm0\n"); break;
    case 0x4C: quit_flag = 1; logf_(1, "Pterm(%d)\n", (int16_t)rd16(a + 2)); break;
    case 0x01: case 0x07: case 0x08: /* Cconin / Crawcin / Cnecin */
        if (kb_h == kb_t) { next_pc = m68k_get_reg(NULL, M68K_REG_PC) - 2; return; }
        set_d0(keybuf[kb_t]); kb_t = (kb_t + 1) & 63; break;
    case 0x02: fputc(rd16(a + 2) & 0xFF, stderr); break;
    case 0x06: /* Crawio */
        if (rd16(a + 2) == 0xFF) {
            if (kb_h == kb_t) set_d0(0); else { set_d0(keybuf[kb_t]); kb_t = (kb_t + 1) & 63; }
        } else fputc(rd16(a + 2) & 0xFF, stderr);
        break;
    case 0x09: { uint32_t s = rd32(a + 2); char c; while ((c = rd8(s++))) if (log_level) fputc(c, stderr); break; }
    case 0x0B: set_d0(kb_h != kb_t ? -1 : 0); break;
    case 0x0E: set_d0(3); break;
    case 0x19: set_d0(0); break;
    case 0x1A: dta = rd32(a + 2); break;
    case 0x2F: set_d0(dta); break;
    case 0x2A: set_d0((2026 - 1980) << 9 | 12 << 5 | 17); break;
    case 0x2C: set_d0(12 << 11); break;
    case 0x30: set_d0(0x1500); break;
    case 0x20: { /* Super */
        uint32_t stack = rd32(a + 2);
        uint32_t ssp = m68k_get_reg(NULL, M68K_REG_A7);
        uint16_t sr = rd16(ssp); uint32_t pc = rd32(ssp + 2);
        logf_(1, "Super(%x) callerSR=%04x ssp=%06x usp=%06x pc=%06x\n", stack, sr, ssp, m68k_get_reg(NULL, M68K_REG_USP), pc);
        if (stack == 1) { set_d0((sr & 0x2000) ? -1 : 0); break; }
        if (!(sr & 0x2000)) {
            uint32_t usp = m68k_get_reg(NULL, M68K_REG_USP);
            uint32_t nssp = stack ? stack : usp;
            set_d0(ssp + 6);
            nssp -= 6; wr16(nssp, sr | 0x2000); wr32(nssp + 2, pc);
            m68k_set_reg(M68K_REG_A7, nssp);
        } else {
            m68k_set_reg(M68K_REG_USP, ssp + 6);
            uint32_t nssp = stack - 6; wr16(nssp, sr & ~0x2000); wr32(nssp + 2, pc);
            m68k_set_reg(M68K_REG_A7, nssp);
            set_d0(0);
        }
        break; }
    case 0x3C: case 0x3D: { /* Fcreate / Fopen (files are kept in memory while open) */
        host_path(rd32(a + 2), path, sizeof path);
        int h = 6; while (h < MAXF && vf[h].used) h++;
        if (h >= MAXF) { set_d0(-35); break; }
        vfile_t *v = &vf[h];
        if (fn == 0x3C) {
            memset(v, 0, sizeof *v); v->writable = 1; v->dirty = 1;
            snprintf(v->path, sizeof v->path, "%s", path);
            vf_flush(v); v->dirty = 0;
        } else {
            FILE *f = fopen(path, "rb");
            logf_(1, "Fopen %s -> %s\n", path, f ? "ok" : "fail");
            if (!f) { set_d0(-33); break; }
            memset(v, 0, sizeof *v); snprintf(v->path, sizeof v->path, "%s", path);
            fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
            vf_reserve(v, n > 0 ? n : 1); v->len = (uint32_t)(fread(v->data, 1, n, f)); fclose(f);
            v->writable = (rd16(a + 6) & 3) != 0;
        }
        if (fn == 0x3C) logf_(1, "Fcreate %s -> ok\n", path);
        v->used = 1; set_d0(h); break; }
    case 0x3E: { int h = rd16(a + 2); if (h < MAXF && vf[h].used) { vf_flush(&vf[h]); vf_free(&vf[h]); set_d0(0); } else set_d0(-37); break; }
    case 0x3F: case 0x40: { /* Fread / Fwrite */
        int h = rd16(a + 2); uint32_t cnt = rd32(a + 4), buf = rd32(a + 8);
        if (h >= MAXF || !vf[h].used) { set_d0(-37); break; }
        vfile_t *v = &vf[h];
        if (fn == 0x3F) {
            uint32_t n = v->pos < v->len ? v->len - v->pos : 0; if (n > cnt) n = cnt;
            for (uint32_t i = 0; i < n; i++) wr8(buf + i, v->data[v->pos + i]);
            v->pos += n; set_d0(n);
        } else {
            if (!v->writable) { set_d0(-36); break; }
            vf_reserve(v, v->pos + cnt);
            for (uint32_t i = 0; i < cnt; i++) v->data[v->pos + i] = rd8(buf + i);
            v->pos += cnt; if (v->pos > v->len) v->len = v->pos; v->dirty = 1;
            set_d0(cnt);
        }
        break; }
    case 0x42: { /* Fseek */
        int32_t off = rd32(a + 2); int h = rd16(a + 6), mode = rd16(a + 8);
        if (h >= MAXF || !vf[h].used) { set_d0(-37); break; }
        vfile_t *v = &vf[h];
        int64_t np = mode == 0 ? off : mode == 1 ? (int64_t)v->pos + off : (int64_t)v->len + off;
        if (np < 0 || np > v->len) { set_d0(-64); break; }
        v->pos = (uint32_t)np; set_d0(v->pos); break; }
    case 0x41: host_path(rd32(a + 2), path, sizeof path); set_d0(remove(path) ? -33 : 0); break;
    case 0x48: { /* Malloc */
        int32_t sz = rd32(a + 2);
        if (sz == -1) { set_d0(heap_end - heap_ptr); break; }
        sz = (sz + 1) & ~1;
        if (heap_ptr + sz > heap_end) { set_d0(0); break; }
        set_d0(heap_ptr); heap_ptr += sz; break; }
    case 0x49: set_d0(0); break;
    case 0x4A: set_d0(0); break;
    case 0x4E: { /* Fsfirst */
        host_path(rd32(a + 2), path, sizeof path);
        FILE *f = fopen(path, "rb");
        if (!f) { set_d0(-33); break; }
        fseek(f, 0, SEEK_END); long sz = ftell(f); fclose(f);
        wr8(dta + 21, 0); wr32(dta + 26, sz);
        const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
        for (int i = 0; i < 14; i++) wr8(dta + 30 + i, i < (int)strlen(base) ? base[i] : 0);
        set_d0(0); break; }
    case 0x4F: set_d0(-49); break;
    default:
        logf_(1, "unhandled GEMDOS %02x\n", fn); set_d0(-32);
    }
}

static uint32_t keytbl_ptrs;

static void bios(void) {
    uint32_t a = args_ptr();
    uint16_t fn = rd16(a);
    logf_(3, "BIOS %d\n", fn);
    switch (fn) {
    case 1: set_d0(kb_h != kb_t ? -1 : 0); break;
    case 2:
        if (rd16(a + 2) != 2) { set_d0(0); break; }
        if (kb_h == kb_t) { next_pc = m68k_get_reg(NULL, M68K_REG_PC) - 2; return; }
        set_d0(keybuf[kb_t]);
        logf_(2, "Bconin -> %08x (ret %06x, caller ret %06x)\n", keybuf[kb_t], rd32(m68k_get_reg(NULL, M68K_REG_A7) + 2),
              rd32((rd16(m68k_get_reg(NULL, M68K_REG_A7)) & 0x2000 ? m68k_get_reg(NULL, M68K_REG_A7) + 6 + 4 : m68k_get_reg(NULL, M68K_REG_USP) + 4)));
        kb_t = (kb_t + 1) & 63; break;
    case 3: if (log_level) fputc(rd16(a + 4) & 0xFF, stderr); break;
    case 4: { /* Rwabs */
        uint16_t rw = rd16(a + 2); uint32_t buf = rd32(a + 4);
        uint16_t cnt = rd16(a + 8), rec = rd16(a + 10);
        logf_(1, "Rwabs rw=%d rec=%d cnt=%d\n", rw, rec, cnt);
        if (!disk_loaded) { set_d0(-2); break; }
        if (rw & 1) { set_d0(-13); break; }
        int err = 0;
        for (int i = 0; i < cnt; i++) {
            int r = rec + i, s2 = r % disk_spt, tt = r / disk_spt;
            int e = disk_read(tt / disk_sides, tt % disk_sides, s2 + 1, buf + i * 512);
            if (e) err = e;
        }
        set_d0(err); break; }
    case 5: { /* Setexc */
        uint16_t v = rd16(a + 2); uint32_t addr = rd32(a + 4);
        set_d0(rd32(v * 4));
        if (addr != 0xFFFFFFFF) wr32(v * 4, addr);
        logf_(2, "Setexc %x -> %06x\n", v, addr);
        break; }
    case 6: set_d0(20); break;
    case 7: set_d0(BPB_AREA); break;
    case 8: set_d0(-1); break;
    case 9: set_d0(0); break;
    case 10: set_d0(3); break;
    case 11: set_d0(shift_state); break;
    default: logf_(1, "unhandled BIOS %d\n", fn); set_d0(0);
    }
}

static uint32_t rnd_state = 0x12345678;

static void xbios(void) {
    uint32_t a = args_ptr();
    uint16_t fn = rd16(a);
    logf_(2, "XBIOS %d\n", fn);
    switch (fn) {
    case 0: break;
    case 2: set_d0((vbase_hi << 16) | (vbase_mid << 8)); break;
    case 3: set_d0(logbase); break;
    case 4: set_d0(shifter_rez); break;
    case 5: { int32_t lg = rd32(a + 2), ph = rd32(a + 6); int16_t rez = rd16(a + 10);
        if (lg >= 0) { logbase = lg; }
        if (ph >= 0) { vbase_hi = ph >> 16; vbase_mid = ph >> 8; wr32(V_BAS_AD, ph); }
        if (rez >= 0) { shifter_rez = rez; wr8(SSHIFTMD, rez); }
        break; }
    case 6: wr32(COLORPTR, rd32(a + 2)); break;
    case 7: { int n = rd16(a + 2) & 15; int16_t c = rd16(a + 4);
        set_d0(palette[n]); if (c >= 0) palette[n] = c & 0x777; break; }
    case 8: { /* Floprd(buf, filler, dev, sect, track, side, count) */
        uint32_t buf = rd32(a + 2); int sect = rd16(a + 12), trk = rd16(a + 14), side = rd16(a + 16), cnt = rd16(a + 18);
        logf_(2, "Floprd t=%d s=%d side=%d n=%d\n", trk, sect, side, cnt);
        if (!disk_loaded) { set_d0(-2); break; }
        int err = 0;
        for (int i = 0; i < cnt; i++) { int e = disk_read(trk, side, sect + i, buf + i * 512); if (e) err = e; }
        set_d0(err); break; }
    case 9: case 10: set_d0(0); break;
    case 12: break;
    case 13: { int n = rd16(a + 2) & 15; logf_(1, "Mfpint %d -> %06x\n", n, rd32(a + 4)); wr32(((mfp.vr & 0xF0) + n) * 4, rd32(a + 4)); break; }
    case 14: set_d0(IOREC_AREA); break;
    case 15: break;
    case 16: set_d0(keytbl_ptrs); break;
    case 17: rnd_state = rnd_state * 3141592621u + 1; set_d0((rnd_state >> 8) & 0xFFFFFF); break;
    case 21: set_d0(0); break;
    case 22: break; case 23: set_d0(0); break;
    case 24: break;
    case 25: { int n = rd16(a + 2) + 1; uint32_t p = rd32(a + 4);
        for (int i = 0; i < n; i++) ikbd_write(rd8(p + i)); break; }
    case 26: { int n = rd16(a + 2) & 15;
        if (n >= 8) { mfp.iera &= ~(1 << (n - 8)); mfp.ipra &= ~(1 << (n - 8)); mfp.imra &= ~(1 << (n - 8)); }
        else        { mfp.ierb &= ~(1 << n); mfp.iprb &= ~(1 << n); mfp.imrb &= ~(1 << n); }
        update_irq(); break; }
    case 27: { int n = rd16(a + 2) & 15;
        if (n >= 8) { mfp.iera |= 1 << (n - 8); mfp.imra |= 1 << (n - 8); }
        else        { mfp.ierb |= 1 << n; mfp.imrb |= 1 << n; }
        update_irq(); break; }
    case 28: { int16_t d = rd16(a + 2); int r = rd16(a + 4);
        if (r & 0x80) psg_write_reg(r & 15, d); set_d0(psg[r & 15]); break; }
    case 29: psg[14] &= rd16(a + 2); break;
    case 30: psg[14] |= rd16(a + 2); break;
    case 31: { /* Xbtimint(timer, ctrl, data, vec) */
        int t = rd16(a + 2) & 3, ctrl = rd16(a + 4), data = rd16(a + 6); uint32_t vec = rd32(a + 8);
        static const int chs[4] = { 13, 8, 5, 4 };
        int ch = chs[t];
        wr32(((mfp.vr & 0xF0) + ch) * 4, vec);
        if (t == 0) mfp.tcr[0] = ctrl; else if (t == 1) mfp.tcr[1] = ctrl;
        else if (t == 2) mfp.tcdcr = (mfp.tcdcr & 0x07) | ((ctrl & 7) << 4);
        else mfp.tcdcr = (mfp.tcdcr & 0x70) | (ctrl & 7);
        mfp.tdr[t] = data; mfp.tcnt[t] = data ? data : 256; mfp.pres[t] = 0;
        if (ch >= 8) { mfp.iera |= 1 << (ch - 8); mfp.imra |= 1 << (ch - 8); }
        else { mfp.ierb |= 1 << ch; mfp.imrb |= 1 << ch; }
        logf_(1, "Xbtimint t=%d ctrl=%d data=%d vec=%06x\n", t, ctrl, data, vec);
        update_irq(); break; }
    case 32: { uint32_t p = rd32(a + 2); set_d0(dosound_ptr);
        if ((int32_t)p >= 0) { dosound_ptr = p; dosound_delay = 0; } break; }
    case 33: set_d0(0); break;
    case 34: set_d0(KBDV_AREA); break;
    case 35: set_d0(0x0F02); break;
    case 37: next_pc = ROM_VSYNC_WAIT; return;
    case 38: m68k_set_reg(M68K_REG_A0, rd32(a + 2)); next_pc = ROM_SUP_CALL; return;
    case 39: break;
    case 64: set_d0(0); break;
    default: logf_(1, "unhandled XBIOS %d\n", fn); set_d0(0);
    }
}

static void linea(void) {
    uint32_t ssp = m68k_get_reg(NULL, M68K_REG_A7);
    uint32_t pc = rd32(ssp + 2);
    uint16_t op = rd16(pc);
    wr32(ssp + 2, pc + 2);
    logf_(2, "Line-A %04x\n", op);
    if (op == 0xA000) {
        m68k_set_reg(M68K_REG_D0, LINEA_BASE);
        m68k_set_reg(M68K_REG_A0, LINEA_BASE);
        m68k_set_reg(M68K_REG_A1, LINEA_FUNCS + 0x40);
        m68k_set_reg(M68K_REG_A2, LINEA_FUNCS);
    }
}

/* ACIA interrupt HLE: parse one IKBD byte, dispatch like TOS */
static int tos_timerc_div;
static void acia_hle(void) {
    m68k_set_reg(M68K_REG_D2, 0);
    if (!acia_full) return;
    uint8_t b = acia_rx; acia_full = 0;
    if (pkt_need == 0) {
        if (b >= 0xF6) {
            pkt_type = b;
            switch (b) {
            case 0xF6: pkt_need = 8; break; case 0xF7: pkt_need = 6; break;
            case 0xF8: case 0xF9: case 0xFA: case 0xFB: pkt_need = 3; break;
            case 0xFC: pkt_need = 7; break; case 0xFD: pkt_need = 3; break;
            case 0xFE: case 0xFF: pkt_need = 2; break;
            }
            pkt[0] = b; pkt_len = 1;
        } else {
            int sc = b & 0x7F, down = !(b & 0x80);
            if (sc == 0x2A) shift_state = down ? (shift_state | 2) : (shift_state & ~2);
            else if (sc == 0x36) shift_state = down ? (shift_state | 1) : (shift_state & ~1);
            else if (sc == 0x1D) shift_state = down ? (shift_state | 4) : (shift_state & ~4);
            else if (sc == 0x38) shift_state = down ? (shift_state | 8) : (shift_state & ~8);
            else if (down) {
                const char *km = (shift_state & 3) ? keymap_hi : keymap_lo;
                int ch = sc < KEYMAP_LEN ? (unsigned char)km[sc] : 0;
                int n = (kb_h + 1) & 63;
                if (n != kb_t) { keybuf[kb_h] = (sc << 16) | ch; kb_h = n; }
            }
            m68k_set_reg(M68K_REG_D2, 2);
        }
    } else {
        pkt[pkt_len++] = b;
    }
    if (pkt_need && pkt_len >= pkt_need) {
        uint32_t buf = KBDV_AREA + 0x40;
        for (int i = 0; i < pkt_len; i++) wr8(buf + i, pkt[i]);
        uint32_t vec = 0;
        switch (pkt_type) {
        case 0xF6: vec = rd32(KBDV_AREA + 12); break;              /* statvec */
        case 0xF8: case 0xF9: case 0xFA: case 0xFB: vec = rd32(KBDV_AREA + 16); break; /* mousevec */
        case 0xFC: vec = rd32(KBDV_AREA + 20); break;              /* clockvec */
        default:   vec = rd32(KBDV_AREA + 24); break;              /* joyvec */
        }
        pkt_need = 0; pkt_len = 0;
        /* TOS hands joystick-interrogate (0xFD) data to joyvec without the header */
        m68k_set_reg(M68K_REG_A0, pkt_type == 0xFD ? buf + 1 : buf);
        m68k_set_reg(M68K_REG_A1, vec);
        m68k_set_reg(M68K_REG_D2, 1);
    } else if (pkt_need) m68k_set_reg(M68K_REG_D2, 2);
    acia_update();
}

static void dump_state(const char *why) {
    char buf[128];
    uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC);
    fprintf(stderr, "*** %s\n", why);
    for (int i = 0; i < 8; i++)
        fprintf(stderr, "D%d=%08x A%d=%08x\n", i, m68k_get_reg(NULL, M68K_REG_D0 + i), i, m68k_get_reg(NULL, M68K_REG_A0 + i));
    fprintf(stderr, "SR=%04x USP=%08x\n", m68k_get_reg(NULL, M68K_REG_SR), m68k_get_reg(NULL, M68K_REG_USP));
    uint32_t ssp = m68k_get_reg(NULL, M68K_REG_A7);
    uint32_t fpc = rd32(ssp + 2);
    fprintf(stderr, "frame: SR=%04x PC=%06x (text+%x)\n", rd16(ssp), fpc, fpc - text_base);
    uint32_t p = fpc > 16 ? fpc - 8 : fpc;
    for (int i = 0; i < 6; i++) { int n = m68k_disassemble(buf, p, M68K_CPU_TYPE_68000);
        fprintf(stderr, "  %06x (t+%05x): %s\n", p, p - text_base, buf); p += n; }
    (void)pc;
    fprintf(stderr, "recent PCs:\n");
    for (int i = 0; i < 40; i++) { uint32_t q = trace_ring[(trace_i - 40 + i) & 63];
        m68k_disassemble(buf, q, M68K_CPU_TYPE_68000);
        fprintf(stderr, "  %06x (t+%05x) %s\n", q, q - text_base, buf); }
}

static uint32_t brk_pc = 0xFFFFFFFF; static int brk_n;
#define OV_HOOK_PC 0x0236AAu
static int ov_game_ok = -1;   /* release v2.0 code present? */
static int ov_check_game(void) {
    return rd16(0x236AA) == 0x43F9 && rd32(0x236AC) == 0x0002023A &&   /* lea struct1,a1 */
           rd16(0x236D0) == 0x4A69 &&                                  /* tst.w 0(a1)    */
           rd16(0x2698E) == 0x207C && rd32(0x26990) == 0x00028902 &&   /* geometry setup */
           rd16(0x28902) == 11 && rd16(0x28910) == 9;
}
void st_instr_hook(unsigned int pc) {
    trace_ring[trace_i++ & 63] = pc;
    if (pc == OV_HOOK_PC) {
        if (ov_game_ok < 0 || (frame_no_g() & 63) == 0) ov_game_ok = ov_check_game();
        if (ov_game_ok) { ov_request = 1; ov_hook_frame = frame_no; m68k_end_timeslice(); }
    }
    if (brk_pc == 0xFFFFFFFF) brk_pc = getenv("BREAKPC") ? strtoul(getenv("BREAKPC"), 0, 16) : 0;
    if (pc == brk_pc && brk_n < (getenv("BREAKN") ? atoi(getenv("BREAKN")) : 3)) {
        brk_n++;
        uint32_t sp = m68k_get_reg(NULL, M68K_REG_A7);
        fprintf(stderr, "BREAK %06x frame=%ld line=%d sp=%06x A0=%06x A1=%06x A2=%06x stack:", pc, frame_no_g(), cur_line_g, sp,
            m68k_get_reg(NULL, M68K_REG_A0), m68k_get_reg(NULL, M68K_REG_A1), m68k_get_reg(NULL, M68K_REG_A2));
        for (int i = 0; i < 24; i++) { uint32_t v = rd32(sp + i * 2); if (v >= 0x20000 && v < 0x90000 && !(v & 1)) fprintf(stderr, " +%d:%06x", i * 2, v); }
        fprintf(stderr, "\n   raw:"); for (int i = 0; i < 12; i++) fprintf(stderr, " %04x", rd16(sp + i * 2));
        fprintf(stderr, "\n   last PCs:"); for (int i = 0; i < 24; i++) fprintf(stderr, " %06x", trace_ring[(trace_i - 24 + i) & 63]);
        fprintf(stderr, "\n");
    }
    if (pc < ROM_BASE || pc >= ROM_BASE + ROM_SIZE) return;
    uint16_t op = rom[pc - ROM_BASE] << 8 | rom[pc - ROM_BASE + 1];
    if ((op & 0xFF00) != 0xF000) return;
    next_pc = pc + 2;
    int n = op & 0xFF;
    switch (n) {
    case 1:  gemdos(); break;
    case 13: bios(); break;
    case 14: xbios(); break;
    case 10: linea(); break;
    case 0x20: acia_hle(); break;
    case 0x41: {
        int d = (++tos_timerc_div & 3) == 0;
        if (d) dosound_tick();
        m68k_set_reg(M68K_REG_D0, d);
        break; }
    case 0x51: call_done = 1; next_pc = pc - 2; m68k_end_timeslice(); break;
    case 0xFF: dump_state("reset"); quit_flag = 1; break;
    default:
        if (n >= 0x80) {
            static const char *names[] = { "", "", "bus error", "address error", "illegal instruction",
                "divide by zero", "CHK", "TRAPV", "privilege violation", "trace", "line-A", "line-F" };
            dump_state(names[n - 0x80]); quit_flag = 1;
        }
    }
    m68k_set_reg(M68K_REG_PC, next_pc);
    if (quit_flag) m68k_end_timeslice();
}

/* ------------------------------------------------------------------ */
/* setup                                                               */
static int load_prg(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return -1; }
    static uint8_t buf[512 * 1024];
    size_t n = fread(buf, 1, sizeof buf, f); fclose(f);
    if (n < 28 || buf[0] != 0x60 || buf[1] != 0x1A) { fprintf(stderr, "not a PRG\n"); return -1; }
    #define B32(p) ((uint32_t)(p)[0] << 24 | (p)[1] << 16 | (p)[2] << 8 | (p)[3])
    uint32_t tlen = B32(buf + 2), dlen = B32(buf + 6), blen = B32(buf + 10), slen = B32(buf + 14);
    uint16_t absflag = buf[26] << 8 | buf[27];
    uint32_t bp = BASEPAGE, tb = bp + 0x100;
    text_base = tb;
    memcpy(ram + tb, buf + 28, tlen + dlen);
    memset(ram + tb + tlen + dlen, 0, blen);
    if (!absflag) {
        uint8_t *r = buf + 28 + tlen + dlen + slen;
        uint32_t off = B32(r); r += 4;
        if (off) {
            uint32_t a = tb + off;
            wr32(a, rd32(a) + tb);
            for (;;) {
                uint8_t c = *r++;
                if (c == 0) break;
                if (c == 1) { a += 254; continue; }
                a += c; wr32(a, rd32(a) + tb);
            }
        }
    }
    uint32_t bss_end = tb + tlen + dlen + blen;
    wr32(bp + 0x00, bp); wr32(bp + 0x04, SCREEN0);
    wr32(bp + 0x08, tb); wr32(bp + 0x0C, tlen);
    wr32(bp + 0x10, tb + tlen); wr32(bp + 0x14, dlen);
    wr32(bp + 0x18, tb + tlen + dlen); wr32(bp + 0x1C, blen);
    wr32(bp + 0x20, bp + 0x80); wr32(bp + 0x24, 0); wr32(bp + 0x2C, 0);
    wr8(bp + 0x80, 0);
    heap_ptr = (bss_end + 0xFF) & ~0xFF; heap_end = SCREEN0 - 0x8000;
    logf_(1, "PRG text=%u data=%u bss=%u at %06x, bss end %06x\n", tlen, dlen, blen, tb, bss_end);
    return 0;
}

static void build_keytbl(void) {
    uint32_t base = KEYTBL_AREA + 12;
    for (int i = 0; i < 128; i++) {
        int n = KEYMAP_LEN;
        wr8(base + i, i < n ? keymap_lo[i] : 0);
        wr8(base + 128 + i, i < n ? keymap_hi[i] : 0);
        wr8(base + 256 + i, i < n ? toupper((unsigned char)keymap_lo[i]) : 0);
    }
    wr32(KEYTBL_AREA, base); wr32(KEYTBL_AREA + 4, base + 128); wr32(KEYTBL_AREA + 8, base + 256);
    keytbl_ptrs = KEYTBL_AREA;
}

int st_init(const char *prg, const char *dir, const char *disk) {
    memset(ram, 0, sizeof ram);
    memcpy(rom, rom_bin, rom_bin_len);
    snprintf(data_dir, sizeof data_dir, "%s", dir);
    if (disk) disk_open(disk);

    /* exception vectors */
    for (int v = 2; v < 12; v++) wr32(v * 4, ROM_EXC_STUBS + (v - 2) * 6);
    for (int v = 12; v < 256; v++) wr32(v * 4, ROM_RTE_ONLY);
    wr32(0x28, ROM_LINEA);
    wr32(0x68, ROM_RTE_ONLY);
    wr32(0x70, ROM_VBL);
    wr32(0x80 + 1 * 4, ROM_TRAP1);
    wr32(0x80 + 2 * 4, ROM_TRAP2);
    wr32(0x80 + 13 * 4, ROM_TRAP13);
    wr32(0x80 + 14 * 4, ROM_TRAP14);
    for (int ch = 0; ch < 16; ch++) wr32((0x40 + ch) * 4, ROM_MFP_STUBS + ch * 8);
    wr32((0x40 + 5) * 4, ROM_TIMERC);
    wr32((0x40 + 6) * 4, ROM_ACIA);

    /* system variables */
    wr32(ETV_TIMER, ROM_RTS_ONLY); wr32(0x404, ROM_RTS_ONLY); wr32(0x408, ROM_RTS_ONLY);
    wr32(0x420, 0x752019F3); wr32(0x43A, 0x237698AA);
    wr32(PHYSTOP, RAM_SIZE); wr32(MEMBOT, BASEPAGE); wr32(MEMTOP, SCREEN0);
    wr16(TIMR_MS, 20); wr16(0x448, 0); wr16(0x44A, 0); wr8(SSHIFTMD, 0);
    wr32(V_BAS_AD, SCREEN0); wr16(VBLSEM, 1); wr16(NVBLS, 8); wr32(VBLQUEUE, VBLQ_AREA);
    wr16(0x484, 7); wr32(SYSBASE, ROM_OS_HEADER); wr16(0x4A6, 1); wr32(0x4C2, 3);
    wr32(0x4A2, 0x0E00); wr32(0x4C6, 0x5000); wr32(0x4FA, 0x7FFF);
    for (int i = 0; i < 9; i++) wr32(KBDV_AREA + i * 4, ROM_RTS_ONLY);
    /* iorec: buf, size, head, tail, lo, hi */
    wr32(IOREC_AREA, IOREC_AREA + 0x20); wr16(IOREC_AREA + 4, 64);
    wr16(BPB_AREA, 512); wr16(BPB_AREA + 2, 2); wr16(BPB_AREA + 4, 1024);
    wr16(BPB_AREA + 6, 7); wr16(BPB_AREA + 8, 5); wr16(BPB_AREA + 10, 6);
    wr16(BPB_AREA + 12, 18); wr16(BPB_AREA + 14, 711);
    build_keytbl();
    for (int i = 0; i < 32; i++) wr32(LINEA_FUNCS + i * 4, ROM_RTS_ONLY);
    wr16(LINEA_BASE - 0x2B4 + 0x2B4 - 12, 320); /* V_X_MAX (-12) */
    wr16(LINEA_BASE - 4, 200);                  /* V_Y_MAX */
    wr16(LINEA_BASE + 0, 4); wr16(LINEA_BASE + 2, 160); /* planes, bytes/line */

    vbase_hi = SCREEN0 >> 16; vbase_mid = SCREEN0 >> 8;
    static const uint16_t defpal[16] = { 0x777, 0x700, 0x070, 0x770, 0x007, 0x707, 0x077, 0x555,
                                         0x333, 0x733, 0x373, 0x773, 0x337, 0x737, 0x377, 0x000 };
    memcpy(palette, defpal, sizeof defpal);

    /* MFP as TOS leaves it */
    memset(&mfp, 0, sizeof mfp);
    mfp.vr = 0x48; mfp.aer = 0x04; mfp.gpip = 0xFF & ~0x80;
    mfp.tcdcr = 0x51; mfp.tdr[2] = 192; mfp.tcnt[2] = 192; mfp.tdr[3] = 2; mfp.tcnt[3] = 2;
    mfp.ierb = (1 << 5) | (1 << 6); mfp.imrb = mfp.ierb;
    psg[7] = 0xFF; psg[14] = 0x07; syn[7] = 0xFF;

    if (load_prg(prg) < 0) return -1;

    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_pulse_reset();   /* reads SSP/PC from 0/4 */
    uint32_t usp = SCREEN0 - 0x100;
    wr32(usp + 4, BASEPAGE);
    m68k_set_reg(M68K_REG_SR, 0x0300);  /* user mode, IPL 3 (no stack swap) */
    m68k_set_reg(M68K_REG_A7, usp);
    m68k_set_reg(M68K_REG_ISP, SSP_TOP);
    m68k_set_reg(M68K_REG_PC, text_base);
    return 0;
}

static void ov_render(void);
static int p4_active(void);
static int p4_on;
static void p4_apply(void);
long frame_no_g(void) { return frame_no; }
void st_run_frame(void) {
    if (p4_on) p4_apply();
    vbl_pending = 1; update_irq();
    vcount = (vbase_hi << 16) | (vbase_mid << 8);
    for (cur_line = 0; cur_line < LINES && !quit_flag; cur_line++) {
        cur_line_g = cur_line;
        int left = CYC_LINE;
        while (left > 0 && !quit_flag) {
            int used = m68k_execute(left);
            left -= used > 0 ? used : 1;
            if (ov_request) { ov_request = 0; ov_render(); }
        }
        mfp_run(CYC_LINE);
        fdc_tick();
        if (cur_line >= FIRST_LINE && cur_line < FIRST_LINE + 200) {
            render_line(cur_line - FIRST_LINE);
            mfp_hbl_event();
        }
        update_irq();
    }
    frame_no++;
    if (getenv("STDBG") && frame_no == atoi(getenv("STDBG"))) {
        fprintf(stderr, "vec118=%06x joyvec=%06x statvec=%06x mousevec=%06x ikbdsys=%06x ierb=%02x imrb=%02x iera=%02x vr=%02x acia_ctrl=%02x\n",
            rd32(0x118), rd32(KBDV_AREA+24), rd32(KBDV_AREA+12), rd32(KBDV_AREA+16), rd32(KBDV_AREA+32), mfp.ierb, mfp.imrb, mfp.iera, mfp.vr, acia_ctrl);
        { FILE *rf = fopen("ram.bin", "wb"); if (rf) { fwrite(ram, 1, RAM_SIZE, rf); fclose(rf); } }
        for (int v = 0x100; v < 0x140; v += 4) fprintf(stderr, " %03x:%06x", v, rd32(v));
        fprintf(stderr, "\n vbl=%06x 400=%06x text=%06x\n", rd32(0x70), rd32(0x400), text_base);
        fprintf(stderr, "SR=%04x A7=%06x USP=%06x ISP=%06x PC=%06x\n", m68k_get_reg(NULL, M68K_REG_SR), m68k_get_reg(NULL, M68K_REG_A7), m68k_get_reg(NULL, M68K_REG_USP), m68k_get_reg(NULL, M68K_REG_ISP), m68k_get_reg(NULL, M68K_REG_PC));
    }
}

/* CRC32 of RAM plus key CPU state, for lockstep desync detection */
uint32_t st_state_crc(void) {
    static uint32_t tab[256]; static int init;
    if (!init) { for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; } init = 1; }
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < RAM_SIZE; i++) c = tab[(c ^ ram[i]) & 0xFF] ^ (c >> 8);
    uint32_t regs[3] = { m68k_get_reg(NULL, M68K_REG_PC), m68k_get_reg(NULL, M68K_REG_SR), m68k_get_reg(NULL, M68K_REG_A7) };
    for (int i = 0; i < 12; i++) c = tab[(c ^ ((uint8_t *)regs)[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

/* ------------------------------------------------------------------ */
/* machine snapshots (save states / rollback)                          */
size_t cpu_state_size(void); void cpu_state_save(void *); void cpu_state_load(const void *);

typedef struct { uint8_t *p; size_t n, cap; int bad; } sbuf_t;
static void sput(sbuf_t *b, const void *src, size_t n) {
    if (b->n + n > b->cap) { b->bad = 1; return; }
    memcpy(b->p + b->n, src, n); b->n += n;
}
static void sget(sbuf_t *b, void *dst, size_t n) {
    if (b->n + n > b->cap) { b->bad = 1; memset(dst, 0, n); return; }
    memcpy(dst, b->p + b->n, n); b->n += n;
}
#define ST_STATE_VERSION 1
#define XFER(b, v) (save ? sput(b, &(v), sizeof(v)) : sget(b, &(v), sizeof(v)))

static void state_io(sbuf_t *b, int save) {
    uint32_t magic = 0x54425354, ver = ST_STATE_VERSION;   /* "TBST" */
    XFER(b, magic); XFER(b, ver);
    if (!save && (magic != 0x54425354 || ver != ST_STATE_VERSION)) { b->bad = 1; return; }
    if (save) sput(b, ram, RAM_SIZE); else sget(b, ram, RAM_SIZE);
    { uint8_t cpu[1024]; size_t cs = cpu_state_size();
      if (save) { cpu_state_save(cpu); sput(b, cpu, cs); } else { sget(b, cpu, cs); if (!b->bad) cpu_state_load(cpu); } }
    XFER(b, quit_flag);
    XFER(b, vbase_hi); XFER(b, vbase_mid); XFER(b, palette); XFER(b, shifter_rez); XFER(b, vcount); XFER(b, logbase);
    XFER(b, mfp); XFER(b, vbl_pending);
    XFER(b, kq); XFER(b, kq_h); XFER(b, kq_t); XFER(b, acia_ctrl); XFER(b, acia_rx); XFER(b, acia_full);
    XFER(b, ikbd_cmd); XFER(b, ikbd_cmd_len); XFER(b, ikbd_cmd_need);
    XFER(b, joy_event_mode); XFER(b, joy_interrogate); XFER(b, mouse_enabled); XFER(b, joy_state);
    XFER(b, keybuf); XFER(b, kb_h); XFER(b, kb_t); XFER(b, pkt); XFER(b, pkt_len); XFER(b, pkt_need); XFER(b, pkt_type); XFER(b, shift_state);
    XFER(b, psg_sel); XFER(b, psg); XFER(b, dosound_ptr); XFER(b, dosound_delay); XFER(b, dosound_temp);
    XFER(b, fdc);
    XFER(b, heap_ptr); XFER(b, heap_end); XFER(b, dta); XFER(b, rnd_state); XFER(b, tos_timerc_div); XFER(b, frame_no);
    /* open files */
    for (int i = 0; i < MAXF; i++) {
        vfile_t *v = &vf[i];
        if (save) {
            uint8_t used = v->used; XFER(b, used);
            if (!used) continue;
            sput(b, v->path, sizeof v->path); XFER(b, v->len); XFER(b, v->pos); XFER(b, v->writable); XFER(b, v->dirty);
            sput(b, v->data, v->len);
        } else {
            uint8_t used; XFER(b, used);
            if (v->used) vf_free(v);
            if (!used || b->bad) continue;
            v->used = 1; sget(b, v->path, sizeof v->path); v->path[sizeof v->path - 1] = 0;
            XFER(b, v->len); XFER(b, v->pos); XFER(b, v->writable); XFER(b, v->dirty);
            { const char *bn = strrchr(v->path, '/'); bn = bn ? bn + 1 : v->path;
              const char *ab = strrchr(alias_path, '/'); ab = ab ? ab + 1 : alias_path;
              char np[600];
              if (alias_path[0] && !strcasecmp(bn, ab)) snprintf(np, sizeof np, "%s", alias_path);
              else snprintf(np, sizeof np, "%s/%s", data_dir, bn);
              memcpy(v->path, np, sizeof np); }
            if (v->len > 16 * 1024 * 1024) { b->bad = 1; v->len = 0; continue; }
            vf_reserve(v, v->len ? v->len : 1); sget(b, v->data, v->len);
        }
    }
    if (!save) {
        memcpy(syn, psg, sizeof syn); wlog_n = 0;   /* audio picks up the restored chip */
        update_irq();
    }
}

size_t st_state_max(void) { return RAM_SIZE + 64 * 1024 + MAXF * (600 + 64 * 1024); }
size_t st_save_state(uint8_t *buf, size_t cap) {
    sbuf_t b = { buf, 0, cap, 0 };
    state_io(&b, 1);
    return b.bad ? 0 : b.n;
}
int st_load_state(const uint8_t *buf, size_t len) {
    sbuf_t b = { (uint8_t *)buf, 0, len, 0 };
    state_io(&b, 0);
    return b.bad ? -1 : 0;
}
/* apply pending sound-chip writes to the synth without producing samples (rollback replays) */
void st_audio_discard(void) {
    for (int i = 0; i < wlog_n; i++) syn_write(wlog[i].r, wlog[i].v);
    wlog_n = 0;
}
uint32_t st_ram_crc(const uint8_t *state) {   /* CRC of the RAM part of a saved state */
    static uint32_t tab[256]; static int init;
    if (!init) { for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; tab[i] = c; } init = 1; }
    const uint8_t *r = state + 8; uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < RAM_SIZE; i++) c = tab[(c ^ r[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

void st_dump_ram(const char *path) { FILE *f = fopen(path, "wb"); if (f) { fwrite(ram, 1, RAM_SIZE, f); fclose(f); } }

/* ------------------------------------------------------------------ */
/* "own view" / big views: a view of one bandit of any size, drawn by  */
/* the game's own renderer in a throwaway copy of the machine, piece   */
/* by piece, and stitched together. The real game state is restored    */
/* bit-for-bit afterwards, so this never affects the actual game.      */
#define OV_MAXW 40
#define OV_MAXH 24
#define CH_W 16                   /* piece size in tiles */
#define CH_H 10
#define CH_ORG (16 * 160 + 8)     /* piece origin in the scratch screen: (16,16) */
static int ov_follow;             /* 0 off, 1 Bandit 1, 2 Bandit 2 */
static int ov_cols = 11, ov_rows = 11;
static int ov_suspend;
static uint32_t ov_view_main[OV_MAXW * 16 * OV_MAXH * 16];
static uint32_t *ov_view = ov_view_main;
static int ov_vw, ov_vh;          /* size of the last rendered view in pixels */
static int ov_twop;               /* the last rendered view came from a 2-player game */
static long ov_frame = -1000;
static int ov_cam_x = -1, ov_cam_y = -1;
static uint8_t *ov_snap;
#define OV_SPLIT 10
#define SLICE_COLS 14                /* 3 players side by side: 14 x 15 tiles each, which with the */
#define SLICE_ROWS 15                /* status underneath fills a 16:9 screen (pixels are 1.2 x as tall as wide) */
typedef struct { int cam_x, cam_y, vw, vh, twop, panel_ok; long frame; } ovctx_t;
static ovctx_t ovc[4];
static uint32_t ov_views[4][416 * 16 * 11];          /* split views: 11 or 26 x 11, or 14 x 15 tiles */
static uint32_t ov_panels[4][2][144 * 64];

void st_set_view(int follow, int cols, int rows) {
    ov_follow = follow;
    if (follow == OV_SPLIT) {
        if (rows > 11) { cols = SLICE_COLS; rows = SLICE_ROWS; }       /* three slices */
        else { cols = cols > 11 ? 26 : 11; rows = 11; }
    }
    for (int k = 0; k < 4; k++) { ovc[k].cam_x = ovc[k].cam_y = -1; ovc[k].frame = -1000; }
    ov_cols = cols < 4 ? 4 : cols > OV_MAXW ? OV_MAXW : cols;
    ov_rows = rows < 4 ? 4 : rows > OV_MAXH ? OV_MAXH : rows;
    ov_cam_x = ov_cam_y = -1; ov_frame = -1000;
}
void st_set_own_view(int mode) { st_set_view(mode, 11, 11); }
void st_own_view_suspend(int on) { ov_suspend = on; }
int  st_own_view_supported(void) { return ov_game_ok > 0; }

/* call game code at addr with the given registers, until it returns (rts) */
static int st_call(uint32_t addr, const uint32_t *dregs, const uint32_t *aregs) {
    uint32_t sp = (m68k_get_reg(NULL, M68K_REG_A7) - 512) & ~1u;
    sp -= 4; wr32(sp, ROM_CALLRET);
    for (int i = 0; i < 8; i++) { if (dregs) m68k_set_reg(M68K_REG_D0 + i, dregs[i]); }
    for (int i = 0; i < 7; i++) { if (aregs) m68k_set_reg(M68K_REG_A0 + i, aregs[i]); }
    m68k_set_reg(M68K_REG_A7, sp);
    m68k_set_reg(M68K_REG_SR, (m68k_get_reg(NULL, M68K_REG_SR) & ~0x0700) | 0x2700);  /* no interrupts */
    m68k_set_reg(M68K_REG_PC, addr);
    call_done = 0;
    for (int budget = 0; budget < 200 && !call_done && !quit_flag; budget++) m68k_execute(20000);
    return call_done ? 0 : -1;
}

#define S1 0x2023Au
#define S2 0x20344u
/* draw one piece: view tiles [tx0,tx0+cw) x [ty0,ty0+ch) of the big view */
static int ov_piece(uint32_t self, uint32_t other, int camx, int camy, int cw, int ch, int px, int py) {
    wr16(0x21762, cw); wr16(0x21764, ch);
    wr16(0x21766, cw * 4); wr16(0x21768, ch * 4);
    wr16(0x2176A, cw * 4 - 4); wr16(0x2176C, ch * 4 - 4);
    wr16(self + 22, camx); wr16(self + 24, camy);
    wr16(self + 78, camx >> 2); wr16(self + 82, camx & 3);
    wr16(self + 80, camy >> 2); wr16(self + 84, camy & 3);
    int rx = px - camx, ry = py - camy;
    int off;
    if (rx > -4 && rx < cw * 4 && ry > -6 && ry < ch * 4)
        off = ((rx & ~3) << 1) + ry * 640;                 /* bandit overlaps this piece */
    else
        off = (CH_H * 16 + 2) * 160 + 144 - CH_ORG;        /* park it in the unused margin */
    wr16(self + 94, (uint16_t)off);
    wr16(self + 108, CH_ORG);
    uint32_t a[7] = { 0, self, other, 0, 0, 0, 0 };
    return st_call(0x236D0, NULL, a);
}

static uint32_t ov_panel_main[2][144 * 64];
static uint32_t (*ov_panel)[144 * 64] = ov_panel_main;
static int ov_panel_ok;
static void ov_render1(int follow) {
    int twop = rd16(0x217B2) != 0;
    if (follow == 9 && twop) return;                 /* "1-player games only" */
    if (rd16(0x217B6) == 17) return;                    /* special full-screen level */
    if (!twop && ov_cols <= 11 && ov_rows <= 11) return; /* 1 player at normal size: nothing to do */
    uint32_t self = S1;
    if (twop && follow == 2) self = S2;
    else if (twop && follow == 3) self = 0x80000;
    else if (twop && follow == 4) self = 0x80200;
    uint32_t other = self == S2 ? S1 : (self == 0x80200 ? S2 : (self == 0x80000 ? S1 : S2));
    if (self >= 0x80000 && !p4_active()) return;
    if ((int16_t)rd16(self) < 0) return;                /* this bandit isn't in play */
    if (!ov_snap) ov_snap = malloc(st_state_max());
    size_t n = st_save_state(ov_snap, st_state_max());
    if (!n) return;
    int saved_wlog = wlog_n;
    int W = ov_cols, H = ov_rows, W4 = W * 4, H4 = H * 4;

    /* camera (4-pixel units): dead zone around the middle, clamped to the map */
    int px = (int16_t)rd16(self + 34), py = (int16_t)rd16(self + 36);
    int mapw = rd16(0x21830) * 4, maph = rd16(0x2182E) * 4;
    int lox = W4 * 3 / 8, hix = W4 * 5 / 8 - 4, loy = H4 * 3 / 8, hiy = H4 * 5 / 8 - 4;
    if (ov_cam_x == -1 || abs(px - ov_cam_x - W4 / 2) > W4 || abs(py - ov_cam_y - H4 / 2) > H4) {
        ov_cam_x = px - W4 / 2 + 2; ov_cam_y = py - H4 / 2 + 2;   /* (re)centre */
    } else {
        int rx = px - ov_cam_x, ry = py - ov_cam_y;
        if (rx < lox) ov_cam_x = px - lox; else if (rx > hix) ov_cam_x = px - hix;
        if (ry < loy) ov_cam_y = py - loy; else if (ry > hiy) ov_cam_y = py - hiy;
    }
    int camx = ov_cam_x, camy = ov_cam_y;
    if (mapw > W4) { if (camx > mapw - W4) camx = mapw - W4; if (camx < 0) camx = 0; }
    else camx = 0;                                       /* level narrower than the view */
    if (maph > H4) { if (camy > maph - H4) camy = maph - H4; if (camy < 0) camy = 0; }
    else camy = 0;
    ov_cam_x = camx; ov_cam_y = camy;

    uint32_t pal[16]; for (int i = 0; i < 16; i++) pal[i] = pal_rgb(palette[i]);
    int vw = W * 16, vh = H * 16, ok = 1;
    /* split into pieces of even size: very thin pieces (1 row) upset the game's renderer */
    int nx = (W + CH_W - 1) / CH_W, ny = (H + CH_H - 1) / CH_H;
    int PW = (W + nx - 1) / nx, PH = (H + ny - 1) / ny;
    for (int ty = 0; ty < H && ok; ty += PH)
    for (int tx = 0; tx < W && ok; tx += PW) {
        int cw = W - tx < PW ? W - tx : PW, ch = H - ty < PH ? H - ty : PH;
        if (tx || ty) st_load_state(ov_snap, n);         /* every piece starts from the same state */
        wr16(0x217B2, 0);
        if (st_call(0x2698E, NULL, NULL)) { ok = 0; break; }   /* one-player geometry */
        if (ov_piece(self, other, camx + tx * 4, camy + ty * 4, cw, ch, px, py)) { ok = 0; break; }
        uint32_t base = rd32(0x21CC2) + CH_ORG;
        for (int y = 0; y < ch * 16; y++) {
            uint32_t row = base + y * 160;
            uint32_t *out = ov_view + (ty * 16 + y) * vw + tx * 16;
            for (int xg = 0; xg < cw; xg++) {
                uint32_t q = row + xg * 8;
                uint16_t p0 = rd16(q), p1 = rd16(q + 2), p2 = rd16(q + 4), p3 = rd16(q + 6);
                for (int bt = 15; bt >= 0; bt--)
                    *out++ = pal[((p0 >> bt) & 1) | (((p1 >> bt) & 1) << 1) | (((p2 >> bt) & 1) << 2) | (((p3 >> bt) & 1) << 3)];
            }
        }
    }
    if (getenv("OVDBG")) fprintf(stderr, "ov_render f%ld self %x ok %d W %d H %d\n", frame_no, self, ok, W, H);
    if (ok) {
        /* black out anything beyond the edges of a small level */
        int mx = (mapw - camx) * 4, my = (maph - camy) * 4;
        for (int y = 0; y < vh; y++) for (int x = 0; x < vw; x++)
            if (x >= mx || y >= my) ov_view[y * vw + x] = 0xFF000000u;
        /* centre levels that are smaller than the view */
        int ox = mx < vw ? ((vw - mx) / 2) & ~3 : 0, oy = my < vh ? ((vh - my) / 2) & ~3 : 0;
        if (ox || oy) {
            for (int y = vh - 1; y >= 0; y--) {
                uint32_t *row = ov_view + y * vw;
                if (y - oy >= 0) {
                    memmove(row + ox, ov_view + (y - oy) * vw, (size_t)(vw - ox) * 4);
                    for (int x = 0; x < ox; x++) row[x] = 0xFF000000u;
                } else for (int x = 0; x < vw; x++) row[x] = 0xFF000000u;
            }
        }
        ov_vw = vw; ov_vh = vh; ov_twop = twop; ov_frame = frame_no;
    }
    ov_panel_ok = 0;
    if (ok && self >= 0x80000) {
        /* bandits 3 and 4 have no status block on the real screen: have the game draw
         * bandit 1's block (or 2's) with this bandit's record in its place, in a clone */
        st_load_state(ov_snap, n);
        uint32_t slot = self == 0x80000 ? S1 : S2;
        uint16_t keep2 = rd16(slot + 2), keep4 = rd16(slot + 4), keep68 = rd16(slot + 68);
        for (int i = -128; i < 0x8A; i++) wr8(slot + i, rd8(self + i));
        wr16(slot + 2, keep2); wr16(slot + 4, keep4); wr16(slot + 68, keep68);
        uint16_t col = self == 0x80000 ? 0x37 : 0x51;                         /* text colour */
        wr16(slot == S1 ? 0x27A6A : 0x27AA8, col);
        int sx0 = slot == S1 ? 0 : 176;
        for (int b = 0; b < 2; b++) {                                         /* blank the block */
            uint32_t scr = rd32(b ? 0x21CC6 : 0x21CC2);
            for (int y = 112; y < 184; y++) for (int x = sx0 / 2; x < sx0 / 2 + 72; x++) wr8(scr + y * 160 + x, 0);
        }
        uint32_t fa[7] = { 0, 0, 0, 0, 0, 0, slot };
        int bad = st_call(0x279EA, NULL, NULL);                                 /* name, cubits */
        wr16(0x21732, col); wr16(slot + 54, 0);                                 /* lives, one per call */
        for (int i = 0; i < 16 && !bad; i++) bad = st_call(0x27820, NULL, fa);
        if (!bad && rd16(slot) == 0 && rd8(self == 0x80000 ? 0x80504 : 0x80505)) {   /* rank, once worked out */
            uint32_t ra[7] = { 0x22796 + 16u * rd16(slot + 120), 0, 0, 0, 0, 0, slot };
            bad = st_call(0x2793E, NULL, ra);
        }
        uint32_t aa[7] = { slot, 0, 0, 0, 0, 0, 0 }, dd[8] = { 0 };              /* carried items: */
        wr16(slot + 126, 0xFFFF);                                               /* none tracked for */
        if (!bad) bad = st_call(0x23C22, dd, aa);                               /* bandits 3/4: "?" */
        if (!bad) {
            int sx = slot == S1 ? 0 : 176;
            for (int b = 0; b < 2; b++) {
                uint32_t scr = rd32(b ? 0x21CC6 : 0x21CC2);
                for (int y = 0; y < 64; y++) for (int xg = 0; xg < 9; xg++) {
                    uint32_t q = scr + (112 + y) * 160 + (sx / 16 + xg) * 8;
                    uint16_t p0 = rd16(q), p1 = rd16(q + 2), p2 = rd16(q + 4), p3 = rd16(q + 6);
                    for (int bt = 15; bt >= 0; bt--)
                        ov_panel[b][y * 144 + xg * 16 + 15 - bt] = pal[((p0 >> bt) & 1) | (((p1 >> bt) & 1) << 1) | (((p2 >> bt) & 1) << 2) | (((p3 >> bt) & 1) << 3)];
                }
            }
            ov_panel_ok = 1;
        }
    }
    st_load_state(ov_snap, n);
    wlog_n = saved_wlog;
}

/* split screen for up to four bandits on one PC: one own view per bandit, each with its own
 * camera, buffer and status block, rendered one after another */
static void ov_render(void) {
    if (!ov_follow || ov_suspend) return;
    if (ov_follow != OV_SPLIT) { ov_render1(ov_follow); return; }
    for (int k = 0; k < 4; k++) {
        ovctx_t *x = &ovc[k];
        ov_view = ov_views[k]; ov_panel = ov_panels[k];
        ov_cam_x = x->cam_x; ov_cam_y = x->cam_y; ov_vw = x->vw; ov_vh = x->vh; ov_twop = x->twop;
        ov_frame = x->frame; ov_panel_ok = x->panel_ok;
        ov_render1(k + 1);
        x->cam_x = ov_cam_x; x->cam_y = ov_cam_y; x->vw = ov_vw; x->vh = ov_vh; x->twop = ov_twop;
        x->frame = ov_frame; x->panel_ok = ov_panel_ok;
    }
    ov_view = ov_view_main; ov_panel = ov_panel_main;
}

/* a view is shown if it is recent, or if the game has stopped drawing altogether (paused,
 * "press spacebar") and it came from the last thing the game drew */
static int ov_view_current(long f) {
    if (f < 0) return 0;                         /* nothing rendered yet */
    if (frame_no - f <= 12) return 1;
    return frame_no - ov_hook_frame > 12 && f >= ov_hook_frame - 2;
}
/* local split screen: a 2 x 2 grid, each cell an 11 x 11 view with that bandit's status beside it */
#define SPLIT_W 834
#define SPLIT_H 408
static uint32_t split_fb[SPLIT_W * SPLIT_H];
/* copy a w x h block of a status block (stride sstride) to the split screen */
static void split_blit(int W, const uint32_t *src, int sstride, int sx, int sy, int w, int h, int dx, int dy) {
    for (int y = 0; y < h; y++) memcpy(split_fb + (dy + y) * W + dx, src + (sy + y) * sstride + sx, (size_t)w * 4);
}
/* three players side by side: a taller view each, with that bandit's whole status block below */
static const uint32_t *slices_display(int *w, int *h) {
    int vw = ov_cols * 16, vh = ov_rows * 16;
    int W = 3 * vw + 4, sh = 58, ny = vh + 2 + sh, H = ny + 2 + 14;    /* status, then the level name */
    int fresh[3], any = 0;
    for (int k = 0; k < 3; k++) {
        fresh[k] = ovc[k].twop && ovc[k].vw == vw && ovc[k].vh == vh && ov_view_current(ovc[k].frame);
        any |= fresh[k];
    }
    if (!any) { *w = ST_W; *h = ST_H; return fb; }          /* title screen, 1-player game, text scenes */
    for (int i = 0; i < W * H; i++) split_fb[i] = 0xFF000000u;
    uint32_t bg = fb[112 * ST_W];                           /* the game flashes its background colour */
    for (int i = W * vh; i < W * H; i++) split_fb[i] = bg;
    for (int k = 0; k < 3; k++) {
        if (!fresh[k]) continue;
        int cx = k * (vw + 2);
        split_blit(W, ov_views[k], vw, 0, 0, vw, vh, cx, 0);
        /* the status block's lines are at rows 10 to 63 */
        if (k < 2) split_blit(W, fb + 112 * ST_W + (k ? 176 : 0), ST_W, 0, 10, 140, 54, cx + (vw - 140) / 2, vh + 4);
        else if (ovc[k].panel_ok) split_blit(W, ov_panels[k][0], 144, 0, 10, 140, 54, cx + (vw - 140) / 2, vh + 4);
    }
    for (int k = 1; k < 3; k++)                                                          /* dividers */
        for (int y = 0; y < ny; y++) for (int x = 0; x < 2; x++) split_fb[y * W + k * (vw + 2) - 2 + x] = 0xFF404040u;
    for (int x = 0; x < W; x++) for (int y = 0; y < 2; y++) split_fb[(vh + y) * W + x] = split_fb[(ny + y) * W + x] = 0xFF404040u;
    split_blit(W, fb, ST_W, 0, 185, ST_W, 14, (W - ST_W) / 2, ny + 2);                   /* level name */
    *w = W; *h = H; return split_fb;
}
static const uint32_t *split_display(int *w, int *h) {
    if (ov_rows > 11) return slices_display(w, h);
    /* two layouts: 11 x 11 views with the status beside them (like the game's own split screen),
     * or wide 26 x 11 views with the status as a strip underneath */
    int vw = ov_cols * 16, side = ov_cols <= 11;
    int cw = side ? 320 : vw, ch = side ? 176 : 176 + 20;          /* one player's cell */
    int W = 2 * cw + 2, H = 2 * ch + 2 + 14;
    int fresh[4], any = 0;
    for (int k = 0; k < 4; k++) {
        fresh[k] = ovc[k].twop && ovc[k].vw == vw && ovc[k].vh == 176 && ov_view_current(ovc[k].frame);
        any |= fresh[k];
    }
    if (!any) { *w = ST_W; *h = ST_H; return fb; }          /* title screen, 1-player game, text scenes */
    for (int i = 0; i < W * H; i++) split_fb[i] = 0xFF000000u;
    for (int k = 0; k < 4; k++) {
        if (!fresh[k]) continue;
        int cx = (k & 1) * (cw + 2), cy = (k >> 1) * (ch + 2);
        for (int y = 0; y < 176; y++) memcpy(split_fb + (cy + y) * W + cx, ov_views[k] + y * vw, (size_t)vw * 4);
        const uint32_t *src = NULL; int stride = 0;
        if (k < 2) { src = fb + 112 * ST_W + (k ? 176 : 0); stride = ST_W; }
        else if (ovc[k].panel_ok) { src = ov_panels[k][0]; stride = 144; }
        if (!src) continue;
        if (side) { split_blit(W, src, stride, 0, 0, 140, 64, cx + 180, cy + 40); continue; }
        /* the status block's lines (cubits at rows 10-17, lives 22-29, rank 35-42, item box
         * 44-63) rearranged into a strip: cubits and rank on top, lives below, item on the right */
        int sy = cy + 176 + 2;
        split_blit(W, src, stride, 0, 10, 100, 8, cx + 2, sy);
        split_blit(W, src, stride, 0, 35, 140, 8, cx + 120, sy);
        split_blit(W, src, stride, 0, 22, 124, 8, cx + 2, sy + 10);
        split_blit(W, src, stride, 24, 44, 32, 18, cx + vw - 34, sy);
    }
    for (int y = 0; y < 2 * ch + 2; y++) for (int x = cw; x < cw + 2; x++) split_fb[y * W + x] = 0xFF404040u;   /* dividers */
    for (int x = 0; x < W; x++) for (int y = ch; y < ch + 2; y++) split_fb[y * W + x] = 0xFF404040u;
    for (int x = 0; x < W; x++) for (int y = 2 * ch + 2; y < 2 * ch + 4 && y < H; y++) split_fb[y * W + x] = 0xFF404040u;
    for (int y = 0; y < 14 && 2 * ch + 4 + y < H; y++)                                  /* level name */
        memcpy(split_fb + (2 * ch + 4 + y) * W + (W - ST_W) / 2, fb + (185 + y) * ST_W, ST_W * 4);
    *w = W; *h = H; return split_fb;
}
/* bottom HUD for the bigger views: the game draws the status block (cubits, lives, rank and
 * carried item, one line each) as a 144 x 64 block, and the level name on the bottom line.
 * Their lines are found by scanning for non-black rows (the 1- and 2-player blocks put them at
 * different heights) and laid out in a fixed-height strip under the view, so nothing covers the
 * map. Each line has a fixed slot, so the strip doesn't jump about as numbers and lives change. */
typedef struct { int y0, y1, x0, x1; } hud_band_t;
static int hud_bands(const uint32_t *src, int stride, int w, int h, hud_band_t *b, int max) {
    int n = 0, in = 0;
    for (int y = 0; y <= h; y++) {
        int x0 = w, x1 = -1;
        if (y < h) for (int x = 0; x < w; x++) if (src[y * stride + x] & 0xFFFFFF) { if (x < x0) x0 = x; x1 = x; }
        if (x1 >= 0) {
            if (!in) { if (n == max) break; b[n].y0 = y; b[n].x0 = x0; b[n].x1 = x1; in = 1; }
            if (x0 < b[n].x0) b[n].x0 = x0;
            if (x1 > b[n].x1) b[n].x1 = x1;
            b[n].y1 = y;
        } else if (in) { in = 0; n++; }
    }
    return n;
}
static uint32_t hud_out[OV_MAXW * 16 * (OV_MAXH * 16 + 32)];
/* copy band b of src to (dx, dy) in hud_out (width W), at most maxw pixels wide */
static void hud_put(const uint32_t *src, int stride, const hud_band_t *b, int W, int dx, int dy, int maxw) {
    int bw = b->x1 - b->x0 + 1, bh = b->y1 - b->y0 + 1;
    if (bw > maxw) bw = maxw;
    if (bw <= 0 || bh > 16) return;
    for (int y = 0; y < bh; y++) memcpy(hud_out + (dy + y) * W + dx, src + (b->y0 + y) * stride + b->x0, (size_t)bw * 4);
}
static const uint32_t *hud_display(const uint32_t *src, int stride, int *w, int *h) {
    int W = ov_vw, one = W >= 600;                   /* 40-wide views: one line, else two */
    int hh = one ? 20 : 26, H = ov_vh + hh;
    memcpy(hud_out, ov_view, (size_t)W * ov_vh * 4);
    for (int i = W * ov_vh; i < W * H; i++) hud_out[i] = 0xFF000000u;
    for (int x = 0; x < W; x++) hud_out[ov_vh * W + x] = 0xFF404040u;          /* divider */
    hud_band_t b[8], nm[2], *item = NULL, *txt[3] = { NULL, NULL, NULL };
    int n = hud_bands(src, stride, 144, 64, b, 8), nt = 0;
    for (int i = 0; i < n; i++) {
        if (b[i].y1 - b[i].y0 >= 11) { if (!item) item = &b[i]; }          /* the item box */
        else if (nt < 3) txt[nt++] = &b[i];                                 /* cubits, lives, rank */
    }
    int nn = hud_bands(fb + 184 * ST_W, ST_W, ST_W, 16, nm, 2);
    int top = ov_vh + 1, right = W - 4;
    if (item) {
        int iw = item->x1 - item->x0 + 1, ih = item->y1 - item->y0 + 1;
        hud_put(src, stride, item, W, W - 4 - iw, top + (hh - 1 - ih) / 2, iw);
        right = W - 4 - iw - 8;
    }
    /* slots: cubits, lives, rank, level name */
    int sx[4], sy[4];
    if (one) { int r = top + 5; sx[0] = 4; sx[1] = 104; sx[2] = 240; sx[3] = 388; sy[0] = sy[1] = sy[2] = sy[3] = r; }
    else     { int r1 = top + 3, r2 = top + 14;
               sx[0] = 4; sy[0] = r1; sx[2] = 112; sy[2] = r1;      /* cubits, rank */
               sx[1] = 4; sy[1] = r2; sx[3] = 140; sy[3] = r2; }    /* lives, name  */
    for (int k = 0; k < 4; k++) {
        hud_band_t *bb = k < 3 ? txt[k] : (nn ? &nm[0] : NULL);
        if (!bb) continue;
        int lim = right;                                   /* up to the next slot on the same line */
        for (int j = 0; j < 4; j++) if (j != k && sy[j] == sy[k] && sx[j] > sx[k] && sx[j] - 8 < lim) lim = sx[j] - 8;
        hud_put(k < 3 ? src : fb + 184 * ST_W, k < 3 ? stride : ST_W, bb, W, sx[k], sy[k], lim - sx[k]);
    }
    *w = W; *h = H; return hud_out;
}
const uint32_t *st_display_framebuffer2(int *w, int *h) {
    if (ov_follow == OV_SPLIT) return split_display(w, h);
    int fresh = ov_follow && ov_view_current(ov_frame);
    if (!fresh) { *w = ST_W; *h = ST_H; return fb; }
    if (ov_vw == 176 && ov_vh == 176 && ov_twop) {        /* classic own view: status beside it */
        static uint32_t out[ST_W * ST_H];
        memset(out, 0, sizeof out);
        for (int y = 0; y < 176; y++) memcpy(out + y * ST_W, ov_view + y * 176, 176 * 4);
        int sx = ov_follow == 1 ? 0 : 176;
        for (int y = 0; y < 64; y++)
            memcpy(out + (40 + y) * ST_W + 180, ov_follow >= 3 && ov_panel_ok ? ov_panel[0] + y * 144 : fb + (112 + y) * ST_W + sx, 140 * 4);
        for (int y = 184; y < 200; y++) memcpy(out + y * ST_W, fb + y * ST_W, ST_W * 4);
        *w = ST_W; *h = ST_H; return out;
    }
    /* this player's status block and the level name, as a strip under the view */
    const uint32_t *src; int stride;
    if (ov_follow >= 3 && ov_panel_ok) { src = ov_panel[0]; stride = 144; }
    else { src = fb + 112 * ST_W + (ov_twop && ov_follow == 1 ? 0 : 176); stride = ST_W; }
    return hud_display(src, stride, w, h);
}
const uint32_t *st_display_framebuffer(void) {
    int w, h; const uint32_t *p = st_display_framebuffer2(&w, &h);
    return (w == ST_W && h == ST_H) ? p : fb;
}

/* ------------------------------------------------------------------ */
/* 4-player mode: two extra bandits, via patches to the game's code    */
/* (release v2.0). The patches live in emulated RAM, so snapshots,     */
/* rollback and network sync cover them automatically.                 */
static const struct { uint32_t site; uint32_t target; uint8_t orig[6]; } p4_sites[] = {
    { 0x23CBC, P4_T_MAIN,    { 0x4D,0xF9,0x00,0x02,0x02,0x3A } },
    { 0x25F90, P4_T_SPAWN,   { 0x4D,0xF9,0x00,0x02,0x02,0x3A } },
    { 0x27774, P4_T_TIMERS,  { 0x4D,0xF9,0x00,0x02,0x02,0x3A } },
    { 0x2747C, P4_T_TOUCH,   { 0x49,0xF9,0x00,0x02,0x03,0x44 } },
    { 0x27118, P4_T_FIRE,    { 0x4B,0xF9,0x00,0x02,0x02,0x3A } },
    { 0x27192, P4_T_SHOTS,   { 0x4D,0xF9,0x00,0x02,0x03,0xCE } },
    { 0x26EE8, P4_T_VISITED, { 0x41,0xF9,0x00,0x02,0x02,0x3A } },
    { 0x23F3C, P4_T_PAIRS,   { 0x4D,0xF9,0x00,0x02,0x02,0x3A } },
    { 0x26D60, P4_T_TARGET,  { 0x41,0xF9,0x00,0x02,0x03,0x44 } },
    { 0x268BC, P4_T_INIT,    { 0x42,0x79,0x00,0x02,0x02,0x3A } },
    { 0x243AC, P4_T_REVIVE,  { 0x4A,0x79,0x00,0x02,0x02,0x3A } },
    { 0x25102, P4_T_ALL,     { 0x4A,0x79,0x00,0x02,0x02,0x3A } },
    { 0x23DD8, P4_T_DISP,    { 0xE5,0x48,0x41,0xF9,0x00,0x02 } },
    { 0x27B8C, P4_T_HS,      { 0x4D,0xF9,0x00,0x02,0x02,0x3A } },
    { 0x23730, P4_T_DRAW,    { 0x24,0x5F,0x4A,0x52,0x6B,0x62 } },
    { 0x278A6, P4_T_RANK,    { 0x4D,0xF9,0x00,0x02,0x03,0x44 } },
    { 0x2572A, P4_T_FLASH,   { 0x4A,0x79,0x00,0x02,0x17,0x98 } },
};
#define P4_IN3  0x80500u
#define P4_FLAG 0x80502u
void st_set_four_players(int on) { p4_on = on; }      /* 0 off, 3 or 4 players (1 = 4) */
static int p4_active(void) { return rd16(0x23CBC) == 0x4EF9 && rd32(0x23CBE) == P4_T_MAIN; }
int st_four_players_active(void) { return p4_active(); }
/* Bandits 3 and 4 use bandit 1's sprites (0x900 bytes at 0x5CCB8: rows of 16 pixels,
 * 4 bitplane words each) recoloured into free RAM: bandit 1 is colours 6 and 4
 * (brown/yellow); bandit 3 gets 3 and 7 (red/pink), bandit 4 gets 1 and 5 (green/white).
 * Only colours 0-7 stay the same on every level. */
#define P4_SPR3 0x97000u
#define P4_SPR4 0x97900u
static void p4_recolor(void) {
    for (uint32_t r = 0; r < 0x900; r += 8) {
        uint16_t p0 = rd16(0x5CCB8 + r), p1 = rd16(0x5CCB8 + r + 2), p2 = rd16(0x5CCB8 + r + 4), p3 = rd16(0x5CCB8 + r + 6);
        uint16_t m6 = ~p0 & p1 & p2 & ~p3, m4 = ~p0 & ~p1 & p2 & ~p3, m = m6 | m4;
        wr16(P4_SPR3 + r, p0 | m); wr16(P4_SPR3 + r + 2, p1 | m4); wr16(P4_SPR3 + r + 4, p2 & ~m); wr16(P4_SPR3 + r + 6, p3);
        wr16(P4_SPR4 + r, p0 | m); wr16(P4_SPR4 + r + 2, p1 & ~m6); wr16(P4_SPR4 + r + 4, p2 & ~m6); wr16(P4_SPR4 + r + 6, p3);
    }
}
static void p4_apply(void) {
    if (!p4_on || p4_active() || !ov_check_game()) return;
    for (size_t i = 0; i < sizeof p4_sites / sizeof p4_sites[0]; i++)
        for (int k = 0; k < 6; k++) if (rd8(p4_sites[i].site + k) != p4_sites[i].orig[k]) {
            logf_(1, "4P: unexpected code at %06x, not patching\n", p4_sites[i].site); p4_on = 0; return; }
    /* The game protects its own code three ways; patching it needs all three handled:
     *  - CRC checks at 0x2386A, 0x2462A (script-triggered) and 0x25168 (game over) that
     *    sabotage the game on a mismatch: make their "OK" branches unconditional;
     *  - level data at 0x44BC4 is decrypted with the code bytes 0x2254E-0x286B4 as the key:
     *    keep an untouched copy of the code at 0x90000 and point the decryption at it. */
    static const struct { uint32_t a; uint16_t orig, val; } guard[] = {
        { 0x2389C, 0x6708, 0x6008 }, { 0x24658, 0x670A, 0x600A }, { 0x2519E, 0x670E, 0x600E } };
    for (int i = 0; i < 3; i++) if (rd16(guard[i].a) != guard[i].orig) {
        logf_(1, "4P: unexpected code at %06x, not patching\n", guard[i].a); p4_on = 0; return; }
    if (rd16(0x24CCC) != 0x43F9 || rd32(0x24CCE) != 0x0002254E || rd16(0x24CE4) != 0xB3FC || rd32(0x24CE6) != 0x000286B4 ||
        rd16(0x24CEC) != 0x43F9 || rd32(0x24CEE) != 0x00022562) { logf_(1, "4P: unexpected decryption code\n"); p4_on = 0; return; }
    #define P4_COPY 0x90000u
    for (uint32_t a = 0x22544; a < 0x288B4; a++) wr8(P4_COPY + (a - 0x22544), rd8(a));
    for (int i = 0; i < 3; i++) wr16(guard[i].a, guard[i].val);
    wr32(0x24CCE, P4_COPY + (0x2254E - 0x22544));
    wr32(0x24CE6, P4_COPY + (0x286B4 - 0x22544));
    wr32(0x24CEE, P4_COPY + (0x22562 - 0x22544));
    for (unsigned i = 0; i < p4_bin_len; i++) wr8(P4_P4_START + i, p4_bin[i]);
    wr16(0x80000, 0xFFFF); wr16(0x80200, 0xFFFF);         /* bandits 3 and 4 not in play yet */
    wr16(0x80400, 0xFFFF); wr16(0x80448, 0xFFFF);         /* their shots */
    wr16(P4_FLAG, p4_on == 3 ? 1 : 2); wr16(0x80504, 0); wr8(P4_IN3, 0); wr8(P4_IN3 + 1, 0);
    for (size_t i = 0; i < sizeof p4_sites / sizeof p4_sites[0]; i++) {
        wr16(p4_sites[i].site, 0x4EF9); wr32(p4_sites[i].site + 2, p4_sites[i].target);
    }
    p4_recolor();
    logf_(1, "4P: patches installed\n");
}
/* joystick for bandit 3 (port 2) or 4 (port 3), IKBD bit layout */
void st_joy_ext(int port, uint8_t bits) {
    if (port < 2 || port > 3 || !p4_active()) return;
    wr8(P4_IN3 + port - 2, bits);
}

void st_get_palette(uint16_t *p) { for (int i = 0; i < 16; i++) p[i] = palette[i]; }

/* is any bandit alive and playing (not on the title screen, a game-over or name entry)? */
int st_bandits_in_play(void) {
    if (!ov_check_game()) return 0;
    static const uint32_t rec[4] = { 0x2023A, 0x20344, 0x80000, 0x80200 };
    for (int i = 0; i < (p4_active() ? 4 : 2); i++) if (rd16(rec[i]) == 0) return 1;
    return 0;
}

/* for save slots: level number, bandits in play, Bandit 1's score (release v2.0 only) */
void st_game_info(int *level, int *players, long *score) {
    *level = *players = 0; *score = 0;
    if (!ov_check_game()) return;
    static const uint32_t rec[4] = { 0x2023A, 0x20344, 0x80000, 0x80200 };
    *level = rd16(0x217B6);
    for (int i = 0; i < (p4_active() ? 4 : 2); i++) if ((int16_t)rd16(rec[i]) >= 0) (*players)++;
    *score = (long)rd32(0x2023A + 6);
}

/* the game's controller setting for bandit 1 or 2 (F1/F2 on the title screen):
 * 0 keyboard (cursor keys + Space), 1 joystick port 0, 2 joystick port 1, 3 computer;
 * -1 if not known (game not running yet) */
int st_controller(int bandit) {
    if (!ov_check_game() || bandit < 1 || bandit > 2) return -1;
    return (int16_t)rd16((bandit == 1 ? 0x2023A : 0x20344) + 62);
}
