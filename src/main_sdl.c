/* Time Bandit native front-end (SDL2).
 *
 * Put TimeBandit.exe next to the Time Bandit v2.0 disk image (.stx).
 * On first run TB.PRG and TIMELORD.HS are extracted from the image.
 *
 * Controls
 *   Bandit 1 (ST joystick 2): arrow keys + Space / Ctrl, or first gamepad
 *   Bandit 2 (ST joystick 1): numpad 8/4/6/2 + numpad 0, or second gamepad
 *   Gamepad Start = "1", Back = "2" (start game)
 *   All other keys go to the ST keyboard (1, 2, F1, F2, letters for high-score names)
 *   Alt+Enter or F11 = fullscreen, F12 = quit
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <SDL.h>
#include <SDL_syswm.h>
#include "st.h"
#include "net.h"
#include "launcher.h"
#ifndef TB_RELAY_URL
#define TB_RELAY_URL "wss://timebandit.moggisan.com"   /* the online relay (RelayURL in TimeBandit.ini overrides) */
#endif
#include <time.h>
#include <ctype.h>
#include <stdint.h>

/* pick the game program from a comma-separated name list */
static int pick_prg(const char *names, char *out, size_t n) {
    static const char *pref[] = { "BANDIT.TOS", "BANDIT.PRG", "TB.PRG", "TIMEBAND.PRG", NULL };
    for (int i = 0; pref[i]; i++) {
        const char *p = SDL_strcasestr(names, pref[i]);
        if (p && (p == names || p[-1] == ',')) { snprintf(out, n, "%s", pref[i]); return 0; }
    }
    const char *p = names;
    while (*p) {
        const char *c = strchr(p, ','); size_t l = c ? (size_t)(c - p) : strlen(p);
        if (l > 4 && (!SDL_strncasecmp(p + l - 4, ".PRG", 4) || !SDL_strncasecmp(p + l - 4, ".TOS", 4))) { snprintf(out, n, "%.*s", (int)l, p); return 0; }
        if (!c) break; p = c + 1;
    }
    return -1;
}

static int file_exists(const char *p) { FILE *f = fopen(p, "rb"); if (f) { fclose(f); return 1; } return 0; }

/* ---------------- key mapping SDL -> ST scancode ---------------- */
static int st_scancode(SDL_Scancode s) {
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9) return 0x02 + (s - SDL_SCANCODE_1);
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F10) return 0x3B + (s - SDL_SCANCODE_F1);
    static const unsigned char letters[26] = {
        0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
        0x31,0x18,0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C };
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) return letters[s - SDL_SCANCODE_A];
    switch (s) {
    case SDL_SCANCODE_0: return 0x0B; case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_UP: return 0x48; case SDL_SCANCODE_DOWN: return 0x50;
    case SDL_SCANCODE_LEFT: return 0x4B; case SDL_SCANCODE_RIGHT: return 0x4D;
    case SDL_SCANCODE_MINUS: return 0x0C; case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_BACKSPACE: return 0x0E; case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_LEFTBRACKET: return 0x1A; case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x1C;
    case SDL_SCANCODE_SEMICOLON: return 0x27; case SDL_SCANCODE_APOSTROPHE: return 0x28;
    case SDL_SCANCODE_GRAVE: return 0x29; case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_BACKSLASH: return 0x2B; case SDL_SCANCODE_COMMA: return 0x33;
    case SDL_SCANCODE_PERIOD: return 0x34; case SDL_SCANCODE_SLASH: return 0x35;
    case SDL_SCANCODE_RSHIFT: return 0x36; case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x38;
    case SDL_SCANCODE_CAPSLOCK: return 0x3A; case SDL_SCANCODE_HOME: return 0x47;
    case SDL_SCANCODE_INSERT: return 0x52; case SDL_SCANCODE_DELETE: return 0x53;
    case SDL_SCANCODE_PAGEUP: return 0x62; /* Help */
    case SDL_SCANCODE_PAGEDOWN: return 0x61; /* Undo */
    default: return 0;
    }
}

/* joystick state: [0] = ST port 0 (Bandit 2), [1] = ST port 1 (Bandit 1) */
static uint8_t kjoy[4], pjoy[4];
static SDL_GameController *pads[4];
/* local_multi: 3-4 players on this PC: gamepad n = Bandit n */

static int local_multi;
/* 3-4 players on one PC: 0 = classic 2 x 2 split, status beside each view; 1 = wide views, status
 * underneath; 2 = three views side by side, status underneath (3 players only) */
static int split_layout;
/* 3-4 players on one PC: W/A/S/D + Left Shift = Bandit 3, I/J/K/L + Right Shift = Bandit 4,
 * while bandits are in play (so the letters still type names in the high-score table) */
static int joy_key_multi(SDL_Scancode s, int down) {
    struct { SDL_Scancode s; int port; uint8_t bit; } m[] = {
        { SDL_SCANCODE_W, 2, JOY_UP }, { SDL_SCANCODE_S, 2, JOY_DOWN }, { SDL_SCANCODE_A, 2, JOY_LEFT },
        { SDL_SCANCODE_D, 2, JOY_RIGHT }, { SDL_SCANCODE_LSHIFT, 2, JOY_FIRE },
        { SDL_SCANCODE_I, 3, JOY_UP }, { SDL_SCANCODE_K, 3, JOY_DOWN }, { SDL_SCANCODE_J, 3, JOY_LEFT },
        { SDL_SCANCODE_L, 3, JOY_RIGHT }, { SDL_SCANCODE_RSHIFT, 3, JOY_FIRE },
    };
    for (size_t i = 0; i < sizeof m / sizeof m[0]; i++)
        if (m[i].s == s) {
            if (!down) { kjoy[m[i].port] &= ~m[i].bit; return st_bandits_in_play(); }
            if (!st_bandits_in_play()) return 0;
            kjoy[m[i].port] |= m[i].bit;
            return 1;
        }
    return 0;
}
static int joy_key(SDL_Scancode s, int down) {
    if (local_multi && joy_key_multi(s, down)) return 1;
    struct { SDL_Scancode s; int port; uint8_t bit; } m[] = {
        { SDL_SCANCODE_UP, 1, JOY_UP }, { SDL_SCANCODE_DOWN, 1, JOY_DOWN },
        { SDL_SCANCODE_LEFT, 1, JOY_LEFT }, { SDL_SCANCODE_RIGHT, 1, JOY_RIGHT },
        { SDL_SCANCODE_SPACE, 1, JOY_FIRE }, { SDL_SCANCODE_RCTRL, 1, JOY_FIRE },
        { SDL_SCANCODE_LCTRL, 1, JOY_FIRE },
        { SDL_SCANCODE_KP_8, 0, JOY_UP }, { SDL_SCANCODE_KP_2, 0, JOY_DOWN },
        { SDL_SCANCODE_KP_4, 0, JOY_LEFT }, { SDL_SCANCODE_KP_6, 0, JOY_RIGHT },
        { SDL_SCANCODE_KP_0, 0, JOY_FIRE }, { SDL_SCANCODE_KP_5, 0, JOY_DOWN },
    };
    for (size_t i = 0; i < sizeof m / sizeof m[0]; i++)
        if (m[i].s == s) {
            if (down) kjoy[m[i].port] |= m[i].bit; else kjoy[m[i].port] &= ~m[i].bit;
            /* Space and the arrows are also keys: Space ends the P pause, and the game's
             * "keyboard" controller setting steers with the cursor keys */
            return s != SDL_SCANCODE_SPACE && s != SDL_SCANCODE_UP && s != SDL_SCANCODE_DOWN &&
                   s != SDL_SCANCODE_LEFT && s != SDL_SCANCODE_RIGHT;
        }
    return 0;
}

/* which bandit each open gamepad drives (0 = none). By default the order Windows finds them;
 * "Assign gamepads" in the menu changes it, remembered by joystick instance while plugged in. */
static int pad_bandit[4];
static SDL_JoystickID assign_inst[5] = { -1, -1, -1, -1, -1 };   /* [bandit] -> pad, -1 = default */
static int assign_used;                                           /* an assignment has been made */
static void poll_pads(void) {
    memset(pjoy, 0, 4);
    for (int i = 0; i < 4; i++) {
        uint8_t b = 0;
        SDL_GameController *c = pads[i];
        if (c && pad_bandit[i]) {
            /* pjoy[0] = ST port 0 (Bandit 2), [1] = port 1 (Bandit 1), [2]/[3] = Bandits 3/4 */
            int bd = pad_bandit[i], port = bd == 1 ? 1 : bd == 2 ? 0 : bd - 1;
            Sint16 x = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX);
            Sint16 y = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY);
            if (y < -12000 || SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_UP)) b |= JOY_UP;
            if (y >  12000 || SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_DOWN)) b |= JOY_DOWN;
            if (x < -12000 || SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_LEFT)) b |= JOY_LEFT;
            if (x >  12000 || SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) b |= JOY_RIGHT;
            if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_A) ||
                SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_B) ||
                SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_X) ||
                SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000) b |= JOY_FIRE;
            pjoy[port] |= b;
        }
    }
}

static void open_pads(void) {
    for (int i = 0; i < 4; i++) { if (pads[i]) { SDL_GameControllerClose(pads[i]); pads[i] = NULL; } pjoy[i] = 0; }
    int k = 0;
    for (int i = 0; i < SDL_NumJoysticks() && k < 4; i++)
        if (SDL_IsGameController(i)) pads[k++] = SDL_GameControllerOpen(i);
    for (int i = 0; i < 4; i++) {
        pad_bandit[i] = 0;
        if (!pads[i]) continue;
        SDL_JoystickID id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i]));
        if (assign_used) { for (int bd = 1; bd <= 4; bd++) if (assign_inst[bd] == id) pad_bandit[i] = bd; }
        else pad_bandit[i] = i + 1;
    }
}
static int pad_index_of(SDL_JoystickID id) {
    for (int i = 0; i < 4; i++)
        if (pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) == id) return i;
    return -1;
}


/* ---------------- local input collection ---------------- */
static uint8_t pend_keys[64]; static int npend;
static void push_key(int sc, int down) { if (npend < 64) pend_keys[npend++] = (uint8_t)(sc | (down ? 0 : 0x80)); }

static uint32_t crc32_buf(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; }
    return ~c;
}
static uint32_t crc32_file(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    static uint8_t b[1 << 20]; size_t n = fread(b, 1, sizeof b, f); fclose(f);
    return crc32_buf(b, n);
}

/* ---------------- lockstep state ---------------- */
/* Players 0..nplayers-1 are Bandits 1..4; player 0 is the host. Every peer simulates the
 * whole game from everyone's inputs. Joiners talk only to the host, which relays. */
#define RING 512
#define MAXP 4
typedef struct { int frame; uint8_t joy, nk; uint8_t keys[32]; } input_t;
static input_t pin[MAXP][RING], used_in[MAXP][RING];
static int conf[MAXP];             /* all inputs of player p up to this frame have arrived */
static int adv_of[MAXP];           /* each player's view of how far ahead it is */
static int nplayers = 2, me;       /* how many play, and which one is us */
static int rollback_from = -1;     /* earliest frame simulated with a wrong guess */
static int cur_frame;              /* next frame to simulate */
static int stat_rollbacks, stat_resim, stat_stalls;
/* artificial latency for testing (NETLAG=ms) */
typedef struct { Uint32 t; int from; uint8_t type; uint16_t len; uint8_t b[64]; } lagmsg_t;
static lagmsg_t lagq[4096]; static int lag_h, lag_t; static int lag_ms;
static uint32_t loc_crc[RING]; static int loc_crc_frame[RING];
static uint32_t rem_crc[MAXP][RING]; static int rem_crc_frame[MAXP][RING];
static int net_mode;          /* 0 off, 1 host, 2 client */
static int net_desync, net_remote_gone;
#define CRC_EVERY 100

static int same_input(const input_t *a, const input_t *b) {
    return a->joy == b->joy && a->nk == b->nk && !memcmp(a->keys, b->keys, a->nk);
}
/* players who dropped out: from frame away_from[p] their bandit gets no input, until back_at[p]
 * if they rejoin. Every PC applies the same frames, decided by the host. */
static int away_from[MAXP] = { -1, -1, -1, -1 }, back_at[MAXP] = { -1, -1, -1, -1 };
static int is_away(int p, int f) { return away_from[p] >= 0 && f >= away_from[p] && (back_at[p] < 0 || f < back_at[p]); }
static int gone_now(int p) { return away_from[p] >= 0 && back_at[p] < 0; }
static int net_lagged_out;
static Uint32 wrongver_at;
static int min_remote_conf(void) {
    int m = 0x7FFFFFFF;
    for (int p = 0; p < nplayers; p++) if (p != me && !gone_now(p) && conf[p] < m) m = conf[p];
    return m;
}
/* host: connection k is player k+1; live = playing, pending = rejoining, not yet sent the game */
static int conn_live[3] = { 1, 1, 1 }, conn_pending[3];
static int rejoin_frame = -1, rejoin_conn = -1;
/* host: pass a joiner's message on to the other joiners */
static void relay(int from, uint8_t type, const uint8_t *b, uint16_t len) {
    if (net_mode != 1) return;
    if (net_is_relay() && from >= 0 && (type == MSG_INPUT || type == MSG_CRC)) return;   /* the relay passed it on */
    for (int k = 0; k < nplayers - 1; k++) if (k != from && conn_live[k] && !conn_pending[k]) net_send_to(k, type, b, len);
}
static void flash_title(const char *msg);
static void mark_away(int p, int f) {
    away_from[p] = f; back_at[p] = -1;
    if (f < cur_frame && (rollback_from < 0 || f < rollback_from)) rollback_from = f;   /* redo guessed frames */
    char m[120]; snprintf(m, sizeof m, "Time Bandit - Bandit %d dropped out (they can rejoin)", p + 1); flash_title(m);
}
static void mark_back(int p, int r, int delay) {
    back_at[p] = r;
    for (int f = r; f < r + delay; f++) { input_t *in = &pin[p][f % RING]; memset(in, 0, sizeof *in); in->frame = f; }
    conf[p] = r + delay - 1;
    char m[120]; snprintf(m, sizeof m, "Time Bandit - Bandit %d is rejoining...", p + 1); flash_title(m);
}
static int g_delay = 2, g_rb = 8;
/* host: a joiner's connection closed or they left: their bandit stands still from now on */
static void host_player_dropped(int k) {
    if (!conn_live[k]) return;
    conn_live[k] = 0; conn_pending[k] = 0; net_close_conn(k);
    if (rejoin_conn == k) { rejoin_conn = -1; rejoin_frame = -1; }
    /* from a frame nobody has reached yet: until then everyone uses the inputs that already
     * reached them (or the same guess, holding the stick), so all PCs agree */
    int p = k + 1, f = conf[p] + 1, fut = cur_frame + g_delay + g_rb + 2;
    if (fut > f) f = fut;
    mark_away(p, f);
    uint8_t m[5] = { (uint8_t)p, (uint8_t)f, (uint8_t)(f >> 8), (uint8_t)(f >> 16), (uint8_t)(f >> 24) };
    relay(-1, MSG_AWAY, m, 5);
}
/* ---- saving and loading in network games ----
 * Every PC runs the same game, so a save is taken by all of them at the same frame, once that
 * frame's inputs are confirmed everywhere. Loading: the host sends its save to everyone and all
 * of them switch to it at the start of the same future frame. Only the host can save or load. */
static int nsave_frame = -1;                 /* save the state at the start of this frame */
static int nsave_slot = 1;                   /* ... into this slot */
static int nload_frame = -1;                 /* switch to the loaded state at the start of this frame */
static uint8_t *nload_z; static uint32_t nload_zlen, nload_got, nload_rawlen; static int nload_hdr;
static uint8_t *nload_state; static size_t nload_state_len;   /* the decoded state, kept for rollbacks */
static uint32_t rd32le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32le(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
/* simple packing: most of the 1 MB of ST memory is zeros. [0][u32 n] = n zero bytes,
 * [1][u16 n][n bytes] = literal bytes */
static size_t pack(const uint8_t *in, size_t n, uint8_t *out) {
    size_t i = 0, o = 0;
    while (i < n) {
        size_t z = 0; while (i + z < n && !in[i + z]) z++;
        if (z >= 8 || i + z == n) { if (z) { out[o++] = 0; wr32le(out + o, (uint32_t)z); o += 4; i += z; } continue; }
        size_t l = 0;
        while (i + l < n && l < 65535) {
            size_t zz = 0; while (i + l + zz < n && !in[i + l + zz] && zz < 8) zz++;
            if (zz >= 8) break;
            l += zz ? zz : 1;
        }
        if (l > 65535) l = 65535;
        out[o++] = 1; out[o++] = l & 0xFF; out[o++] = l >> 8; memcpy(out + o, in + i, l); o += l; i += l;
    }
    return o;
}
static size_t unpack(const uint8_t *in, size_t n, uint8_t *out, size_t cap) {
    size_t i = 0, o = 0;
    while (i < n) {
        if (in[i] == 0 && i + 5 <= n) { uint32_t z = rd32le(in + i + 1); if (o + z > cap) return 0; memset(out + o, 0, z); o += z; i += 5; }
        else if (in[i] == 1 && i + 3 <= n) { size_t l = in[i + 1] | in[i + 2] << 8; if (i + 3 + l > n || o + l > cap) return 0;
            memcpy(out + o, in + i + 3, l); o += l; i += 3 + l; }
        else return 0;
    }
    return o;
}
static void handle_msg(int from, uint8_t type, const uint8_t *b, uint16_t len) {
    if (type == MSG_SAVE && len >= 4 && net_mode == 2) { nsave_frame = (int)rd32le(b); nsave_slot = len >= 5 ? b[4] : 1; return; }
    if (type == MSG_LOAD && len >= 12 && net_mode == 2) {
        nload_frame = (int)rd32le(b); nload_zlen = rd32le(b + 4); nload_rawlen = rd32le(b + 8); nload_hdr = 1;
        free(nload_state); nload_state = NULL;
        return;
    }
    if (type == MSG_LOADDATA && len >= 4 && net_mode == 2) {
        uint32_t off = rd32le(b);
        if (!nload_z) nload_z = malloc(4u << 20);
        if (off == 0) nload_got = 0;
        if (nload_z && off + (len - 4u) <= (4u << 20)) { memcpy(nload_z + off, b + 4, len - 4); nload_got += len - 4; }
        return;
    }
    if (type == MSG_INPUT && len >= 8) {
        int p = b[0];
        int f = b[1] | b[2] << 8 | b[3] << 16 | b[4] << 24;
        if (p >= nplayers || p == me) return;
        input_t *in = &pin[p][f % RING];
        in->frame = f; in->joy = b[5]; in->nk = b[6] > 32 ? 32 : b[6];
        adv_of[p] = (int8_t)b[7];
        memcpy(in->keys, b + 8, in->nk);
        if (f > conf[p]) conf[p] = f;            /* TCP keeps them in order */
        /* already simulated this frame with a guess? */
        if (f < cur_frame && used_in[p][f % RING].frame == f && !same_input(&used_in[p][f % RING], in))
            if (rollback_from < 0 || f < rollback_from) rollback_from = f;
        relay(from, type, b, len);
    } else if (type == MSG_CRC && len >= 9) {
        int p = b[0];
        int f = b[1] | b[2] << 8 | b[3] << 16 | b[4] << 24;
        uint32_t c = b[5] | b[6] << 8 | b[7] << 16 | (uint32_t)b[8] << 24;
        if (p >= nplayers || p == me) return;
        int slot = (f / CRC_EVERY) % RING;
        rem_crc[p][slot] = c; rem_crc_frame[p][slot] = f;
        relay(from, type, b, len);
    } else if (type == MSG_BYE) {
        if (net_mode == 1) host_player_dropped(from);       /* a joiner left: the game goes on */
        else { net_remote_gone = 1; if (len >= 1 && b[0] == 'L') net_lagged_out = 1; }   /* the host left, or dropped us */
    } else if (type == MSG_AWAY && len >= 5 && net_mode == 2) {
        int p = b[0]; if (p < nplayers && p != me) mark_away(p, (int)rd32le(b + 1));
    } else if (type == MSG_BACK && len >= 5 && net_mode == 2) {
        int p = b[0]; if (p < nplayers && p != me) mark_back(p, (int)rd32le(b + 1), g_delay);
    } else if (type == MSG_RESUME && len >= 12 && net_mode == 2) {
        nload_frame = (int)rd32le(b); nload_zlen = rd32le(b + 4); nload_rawlen = rd32le(b + 8); nload_hdr = 1;
        free(nload_state); nload_state = NULL;
    }
}
static int pump_net(int timeout_ms) {
    uint8_t t, buf[8192]; uint16_t l;
    int r = 0, nconn = net_mode == 1 ? nplayers - 1 : 1;
    for (int k = 0; k < nconn; k++) {
        if (net_mode == 1 && !conn_live[k]) continue;
        int tmo = k == 0 ? timeout_ms : 0;
        while ((r = net_recv_from(k, &t, buf, &l, tmo)) == 1) {
            if (lag_ms && l <= 64 && t != MSG_BYE) {
                lagmsg_t *q = &lagq[lag_h]; q->t = SDL_GetTicks(); q->from = k; q->type = t; q->len = l; memcpy(q->b, buf, l);
                lag_h = (lag_h + 1) % 4096;
            } else handle_msg(k, t, buf, l);
            tmo = 0;
        }
        if (r < 0) { if (net_mode == 1) { host_player_dropped(k); continue; } return -1; }
    }
    while (lag_t != lag_h && SDL_GetTicks() - lagq[lag_t].t >= (Uint32)lag_ms) {
        handle_msg(lagq[lag_t].from, lagq[lag_t].type, lagq[lag_t].b, lagq[lag_t].len); lag_t = (lag_t + 1) % 4096;
    }
    return 0;   /* -1 = a connection closed */
}
static void send_all(uint8_t type, const void *b, uint16_t len) {
    if (net_mode == 1 && net_is_relay()) net_send_all(type, b, len);
    else if (net_mode == 1) { for (int k = 0; k < nplayers - 1; k++) if (conn_live[k] && !conn_pending[k]) net_send_to(k, type, b, len); }
    else net_send(type, b, len);
}
static void send_input(const input_t *in, int adv) {
    uint8_t b[8 + 32];
    b[0] = (uint8_t)me;
    b[1] = in->frame; b[2] = in->frame >> 8; b[3] = in->frame >> 16; b[4] = in->frame >> 24;
    b[5] = in->joy; b[6] = in->nk; b[7] = (uint8_t)(int8_t)(adv < -100 ? -100 : adv > 100 ? 100 : adv);
    memcpy(b + 8, in->keys, in->nk);
    send_all(MSG_INPUT, b, 8 + in->nk);
}
/* the input of player p for frame f: the real one if it has arrived, else a guess */
static input_t input_for(int p, int f) {
    input_t g; memset(&g, 0, sizeof g); g.frame = f;
    if (is_away(p, f)) return g;                                /* dropped out: stands still */
    if (pin[p][f % RING].frame == f) return pin[p][f % RING];
    if (conf[p] >= 0) g.joy = pin[p][conf[p] % RING].joy;   /* assume they keep holding the stick */
    return g;
}
/* Bandit 1's player (arrows / pad 1) and Bandit 2's player (numpad / pad 2) are sent to whichever
 * ST joystick port the game's controller setting for that bandit reads (F1/F2 on the title
 * screen); before the game says, Bandit 1 = port 1 and Bandit 2 = port 0 as the game defaults */
static void route_joys(uint8_t b1, uint8_t b2) {
    uint8_t port[2] = { 0, 0 };
    int t1 = st_controller(1), t2 = st_controller(2);
    if (getenv("CTRLDBG") && (b1 || b2)) { static int last = -99; if (t1 * 10 + t2 != last) { last = t1 * 10 + t2; fprintf(stderr, "controllers b1=%d b2=%d\n", t1, t2); } }
    if (t1 < 0) t1 = 2;
    if (t2 < 0) t2 = 1;
    if (t1 == 1) port[0] |= b1; else if (t1 == 2) port[1] |= b1;
    if (t2 == 1) port[0] |= b2; else if (t2 == 2) port[1] |= b2;
    st_joy(0, port[0]); st_joy(1, port[1]);
}
/* apply frame f's inputs, in player order, identically on every machine */
static void apply_frame_inputs(int f) {
    input_t in[MAXP];
    for (int p = 0; p < nplayers; p++) {
        in[p] = input_for(p, f);
        if (p != me) used_in[p][f % RING] = in[p];
    }
    for (int p = 0; p < nplayers; p++)
        for (int i = 0; i < in[p].nk; i++) st_key(in[p].keys[i] & 0x7F, !(in[p].keys[i] & 0x80));
    route_joys(in[0].joy, in[1].joy);
    if (nplayers > 2) st_joy_ext(2, in[2].joy); /* Bandits 3 and 4 */
    if (nplayers > 3) st_joy_ext(3, in[3].joy);
}
#define SNAPS 64
static uint8_t *snap[SNAPS]; static size_t snap_len[SNAPS]; static int snap_frame[SNAPS];

/* ---------------- save states (F5 / F8) ---------------- */
static char save_path[1200]; static uint32_t save_disk_crc;
static Uint32 msg_until; static SDL_Window *g_win;
static void flash_title(const char *msg) { SDL_SetWindowTitle(g_win, msg); msg_until = SDL_GetTicks() + 2000; if (getenv("NETLOG")) fprintf(stderr, "%s\n", msg); }
/* save slots 1-5: slot 1 is TimeBandit.sav (as before), the others TimeBandit-2.sav ... */
#define NSLOTS 5
static int cur_slot = 1;
static char save_dir[1100];
static void slot_path(int slot, char *out, size_t n) {
    if (slot <= 1) snprintf(out, n, "%s", save_path);
    else snprintf(out, n, "%s/TimeBandit-%d.sav", save_dir, slot);
}
/* file layout: "TBSAV2\0\0", disk crc u32, time i64, level u16, players u16, score u32, state
 * (older "TBSAV1" files have no time/level/players/score) */
static void save_state_file(int slot) {
    size_t cap = st_state_max(); uint8_t *b = malloc(cap);
    size_t n = b ? st_save_state(b, cap) : 0;
    char path[1200]; slot_path(slot, path, sizeof path);
    FILE *f = n ? fopen(path, "wb") : NULL;
    if (f) {
        int lv, pl; long sc; st_game_info(&lv, &pl, &sc);
        int64_t t = (int64_t)time(NULL); uint16_t l16 = (uint16_t)lv, p16 = (uint16_t)pl; uint32_t s32 = (uint32_t)sc;
        fwrite("TBSAV2\0\0", 1, 8, f); fwrite(&save_disk_crc, 1, 4, f);
        fwrite(&t, 1, 8, f); fwrite(&l16, 1, 2, f); fwrite(&p16, 1, 2, f); fwrite(&s32, 1, 4, f);
        fwrite(b, 1, n, f); fclose(f);
        char m[120]; snprintf(m, sizeof m, "Time Bandit - game saved in slot %d (F8 loads it)", slot);
        flash_title(m); cur_slot = slot;
    } else flash_title("Time Bandit - couldn't save the game");
    free(b);
}
/* one line describing a slot, for the menu */
static void net_slot_path(int slot, char *out, size_t n);
static void slot_info(int slot, char *out, size_t n) {
    char path[1200];
    if (net_mode) {
        net_slot_path(slot, path, sizeof path);
        FILE *nf = fopen(path, "rb");
        if (!nf) { snprintf(out, n, "Slot %d   - empty -", slot); return; }
        uint8_t h[32]; size_t r = fread(h, 1, 32, nf); fclose(nf);
        if (r >= 32 && !memcmp(h, "TBNSV2", 6)) {
            int64_t t; memcpy(&t, h + 16, 8); time_t tt = (time_t)t; struct tm *tm = localtime(&tt); char ts[40] = "";
            if (tm) strftime(ts, sizeof ts, "%b %d %H:%M", tm);
            snprintf(out, n, "Slot %d   %s  %dP  %lu cubits", slot, ts, h[6], (unsigned long)rd32le(h + 28));
        } else snprintf(out, n, "Slot %d   %dP network game", slot, r > 6 ? h[6] : 2);
        return;
    }
    slot_path(slot, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(out, n, "Slot %d   - empty -", slot); return; }
    uint8_t h[28]; size_t r = fread(h, 1, 28, f); fclose(f);
    if (r >= 28 && !memcmp(h, "TBSAV2", 6)) {
        int64_t t; uint16_t lv, pl; uint32_t sc;
        memcpy(&t, h + 12, 8); memcpy(&lv, h + 20, 2); memcpy(&pl, h + 22, 2); memcpy(&sc, h + 24, 4);
        time_t tt = (time_t)t; struct tm *tm = localtime(&tt); char ts[40] = "";
        if (tm) strftime(ts, sizeof ts, "%b %d %H:%M", tm);
        snprintf(out, n, "Slot %d   %s  %dP  %lu cubits", slot, ts, pl ? pl : 1, (unsigned long)sc);
    } else snprintf(out, n, "Slot %d   saved game", slot);
}
static int min_remote_conf(void);
static char nsave_path[1200];
/* network save slots: slot 1 is TimeBandit-net.sav, the others TimeBandit-net-2.sav ...
 * file: "TBNSV2", players, 0, disk crc u32, state length u32, time i64, level u16, 0 u16,
 * score u32, then the packed state ("TBNSV1" files have only the first 16 bytes) */
static void net_slot_path(int slot, char *out, size_t n) {
    if (slot <= 1) snprintf(out, n, "%s", nsave_path);
    else { snprintf(out, n, "%s", nsave_path); char *d = strrchr(out, '.'); if (d) snprintf(d, n - (d - out), "-%d.sav", slot); }
}
/* called every frame in a network game: take a pending save once its frame is final */
static void net_save_poll(int frame) {
    if (nsave_frame < 0 || frame < nsave_frame || min_remote_conf() < nsave_frame - 1) return;
    int s = nsave_frame % SNAPS;
    if (snap_frame[s] != nsave_frame) { nsave_frame = -1; flash_title("Time Bandit - couldn't save the game"); return; }
    uint8_t *z = malloc(snap_len[s] + snap_len[s] / 2 + 64);
    size_t zl = z ? pack(snap[s], snap_len[s], z) : 0;
    char path[1200]; net_slot_path(nsave_slot, path, sizeof path);
    FILE *f = zl ? fopen(path, "wb") : NULL;
    if (f) {
        int lv, pl; long sc; st_game_info(&lv, &pl, &sc);
        uint8_t h[32]; memset(h, 0, sizeof h); memcpy(h, "TBNSV2", 6); h[6] = (uint8_t)nplayers;
        memcpy(h + 8, &save_disk_crc, 4); wr32le(h + 12, (uint32_t)snap_len[s]);
        int64_t t = (int64_t)time(NULL); memcpy(h + 16, &t, 8);
        h[24] = (uint8_t)lv; h[25] = (uint8_t)(lv >> 8); wr32le(h + 28, (uint32_t)sc);
        fwrite(h, 1, 32, f); fwrite(z, 1, zl, f); fclose(f);
        cur_slot = nsave_slot;
        if (getenv("NETLOG")) fprintf(stderr, "[p%d] saved frame %d ramcrc %08x\n", me + 1, nsave_frame, st_ram_crc(snap[s]));
        char m[120];
        snprintf(m, sizeof m, net_mode == 1 ? "Time Bandit - network game saved in slot %d on every PC" : "Time Bandit - the host saved the game (slot %d)", nsave_slot);
        flash_title(m);
    } else flash_title("Time Bandit - couldn't save the game");
    free(z);
    nsave_frame = -1;
}
static void net_save_request(int frame, int delay, int rb, int slot) {
    if (net_mode != 1) { flash_title("Time Bandit - only the host can save or load a network game"); return; }
    if (nsave_frame >= 0 || nload_frame >= 0) return;
    nsave_frame = frame + delay + rb + 2;           /* a frame nobody has reached yet */
    nsave_slot = slot;
    uint8_t m[5]; wr32le(m, (uint32_t)nsave_frame); m[4] = (uint8_t)slot;
    for (int k = 0; k < nplayers - 1; k++) net_send_to(k, MSG_SAVE, m, 5);
}
static void net_load_request(int frame, int delay, int rb, int slot) {
    if (net_mode != 1) { flash_title("Time Bandit - only the host can save or load a network game"); return; }
    if (nsave_frame >= 0 || nload_frame >= 0) return;
    char path[1200]; net_slot_path(slot, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) { char m[120]; snprintf(m, sizeof m, "Time Bandit - network save slot %d is empty", slot); flash_title(m); return; }
    uint8_t h[32]; size_t zl = 0; uint8_t *z = malloc(4u << 20);
    if (fread(h, 1, 16, f) == 16 && z) {
        if (!memcmp(h, "TBNSV2", 6) && fread(h + 16, 1, 16, f) != 16) zl = 0;
        else zl = fread(z, 1, 4u << 20, f);
    }
    fclose(f);
    uint32_t dc; memcpy(&dc, h + 8, 4);
    if (!zl || (memcmp(h, "TBNSV1", 6) && memcmp(h, "TBNSV2", 6))) { flash_title("Time Bandit - network save file is damaged"); free(z); return; }
    cur_slot = slot;
    if (dc != save_disk_crc) { flash_title("Time Bandit - that save is from a different disk image"); free(z); return; }
    if (h[6] != nplayers) {
        char t[160]; snprintf(t, sizeof t, "Time Bandit - that save is from a %d-player game; this one has %d", h[6], nplayers);
        flash_title(t); free(z); return; }
    free(nload_state); nload_state = malloc(st_state_max());
    nload_state_len = nload_state ? unpack(z, zl, nload_state, st_state_max()) : 0;
    if (!nload_state_len || nload_state_len != rd32le(h + 12)) { flash_title("Time Bandit - network save file is damaged"); free(z); return; }
    nload_frame = frame + delay + rb + 2;
    uint8_t m[12]; wr32le(m, (uint32_t)nload_frame); wr32le(m + 4, (uint32_t)zl); wr32le(m + 8, (uint32_t)nload_state_len);
    for (int k = 0; k < nplayers - 1; k++) {
        net_send_to(k, MSG_LOAD, m, 12);
        uint8_t ch[4 + 8000];
        for (uint32_t off = 0; off < zl; off += 8000) {
            uint32_t n = zl - off < 8000 ? zl - off : 8000;
            wr32le(ch, off); memcpy(ch + 4, z + off, n);
            net_send_to(k, MSG_LOADDATA, ch, (uint16_t)(4 + n));
        }
    }
    free(z);
    flash_title("Time Bandit - loading the saved network game on every PC...");
}
/* host: a dropped player connecting again. They get their old bandit back: from frame R
 * (a frame nobody has reached yet) their inputs count again, and once R is final the host
 * sends them the game as it is at R plus everyone's inputs since. */
static char g_hs_path[1200]; static uint32_t g_dcrc;
static void send_input_of(int k, int q, int f) {
    input_t *in = &pin[q][f % RING];
    if (in->frame != f) return;
    uint8_t b[8 + 32];
    b[0] = (uint8_t)q; wr32le(b + 1, (uint32_t)f); b[5] = in->joy; b[6] = in->nk; b[7] = 0;
    memcpy(b + 8, in->keys, in->nk);
    net_send_to(k, MSG_INPUT, b, (uint16_t)(8 + in->nk));
}
static void host_rejoin_poll(int frame, int delay, int rb) {
    if (net_mode != 1) return;
    if (rejoin_conn < 0) {
        int r = net_accept_poll(0);
        if (r > 0) {
            int k = r - 1, p = k + 1;
            uint8_t t, b[8192]; uint16_t l; int rr = 0;
            for (int tries = 0; tries < 60 && (rr = net_recv_from(k, &t, b, &l, 50)) == 0; tries++) { }
            uint8_t w[15 + 4096]; memset(w, 0, 15);
            if (rr != 1 || t != MSG_HELLO || l < 12 || memcmp(b, "TBN4", 4) || rd32le(b + 8) != st_game_build()) {
                w[0] = 2; wr32le(w + 11, st_game_build()); net_send_to(k, MSG_WELCOME, w, 15); net_close_conn(k);
                flash_title("Time Bandit - a player with a different version of TimeBandit.exe tried to join"); return; }
            else if (rd32le(b + 4) != g_dcrc) w[0] = 1;
            else if (p >= nplayers || !gone_now(p)) w[0] = 3;               /* nobody's place is free */
            if (w[0]) { net_send_to(k, MSG_WELCOME, w, 11); net_close_conn(k); return; }
            FILE *hf = fopen(g_hs_path, "rb"); int hl = 0;
            if (hf) { hl = (int)fread(w + 11, 1, 4096, hf); fclose(hf); }
            w[1] = (uint8_t)delay; memcpy(w + 2, &g_dcrc, 4); w[6] = hl & 0xFF; w[7] = hl >> 8;
            w[8] = (uint8_t)rb; w[9] = (uint8_t)p; w[10] = (uint8_t)(nplayers | 0x80);   /* 0x80: rejoining */
            net_send_to(k, MSG_WELCOME, w, 11 + hl);
            int R = frame + delay + rb + 2;
            mark_back(p, R, delay);
            uint8_t m[5] = { (uint8_t)p }; wr32le(m + 1, (uint32_t)R);
            relay(-1, MSG_BACK, m, 5);
            conn_live[k] = 1; conn_pending[k] = 1; rejoin_conn = k; rejoin_frame = R;
        }
        return;
    }
    if (frame < rejoin_frame || min_remote_conf() < rejoin_frame - 1) return;
    int k = rejoin_conn, R = rejoin_frame, s = R % SNAPS;
    rejoin_conn = -1; rejoin_frame = -1;
    if (snap_frame[s] != R) { host_player_dropped(k); return; }
    uint8_t *z = malloc(snap_len[s] + snap_len[s] / 2 + 64);
    size_t zl = z ? pack(snap[s], snap_len[s], z) : 0;
    if (!zl) { free(z); host_player_dropped(k); return; }
    uint8_t m[12]; wr32le(m, (uint32_t)R); wr32le(m + 4, (uint32_t)zl); wr32le(m + 8, (uint32_t)snap_len[s]);
    net_send_to(k, MSG_RESUME, m, 12);
    uint8_t ch[4 + 8000];
    for (uint32_t off = 0; off < zl; off += 8000) {
        uint32_t n = zl - off < 8000 ? (uint32_t)(zl - off) : 8000;
        wr32le(ch, off); memcpy(ch + 4, z + off, n);
        net_send_to(k, MSG_LOADDATA, ch, (uint16_t)(4 + n));
    }
    free(z);
    for (int q = 0; q < nplayers; q++) {                 /* everyone else's state and inputs since R */
        if (q == k + 1) continue;
        if (away_from[q] >= 0) {
            uint8_t a[5] = { (uint8_t)q }; wr32le(a + 1, (uint32_t)away_from[q]); net_send_to(k, MSG_AWAY, a, 5);
            if (back_at[q] >= 0) { wr32le(a + 1, (uint32_t)back_at[q]); net_send_to(k, MSG_BACK, a, 5); }
        }
        int last = q == me ? conf[me] : conf[q];
        for (int f = R; f <= last; f++) send_input_of(k, q, f);
    }
    conn_pending[k] = 0;
}
/* joiner: is the host's save complete? decode it once */
static int net_load_ready(void) {
    if (nload_state) return 1;
    if (!nload_hdr || nload_got < nload_zlen || !nload_z) return 0;
    nload_state = malloc(st_state_max());
    nload_state_len = nload_state ? unpack(nload_z, nload_zlen, nload_state, st_state_max()) : 0;
    if (nload_state_len != nload_rawlen) { nload_state_len = 0; return -1; }
    return 1;
}
static void load_state_file(int slot) {
    char path[1200]; slot_path(slot, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) { char m[120]; snprintf(m, sizeof m, "Time Bandit - slot %d is empty", slot); flash_title(m); return; }
    size_t cap = st_state_max() + 64; uint8_t *b = malloc(cap);
    size_t n = fread(b, 1, cap, f); fclose(f);
    uint32_t dc; memcpy(&dc, b + 8, 4);
    size_t hl = n >= 28 && !memcmp(b, "TBSAV2", 6) ? 28 : 12;
    if (n < hl || (memcmp(b, "TBSAV1", 6) && memcmp(b, "TBSAV2", 6))) flash_title("Time Bandit - save file is damaged");
    else if (dc != save_disk_crc) flash_title("Time Bandit - that save is from a different disk image");
    else if (st_load_state(b + hl, n - hl)) flash_title("Time Bandit - save file is damaged");
    else { char m[120]; snprintf(m, sizeof m, "Time Bandit - slot %d loaded", slot); flash_title(m); cur_slot = slot; }
    free(b);
}

static int from_launcher;
static int view_size;   /* 0 original, 1 own (net), 2 full, 3 large, 4 wide */
static const char *view_names[] = { "original view", "own view (single-player size)", "full screen view (20x12)",
                                    "large view (28x18)", "widescreen view (40x20)" };
static void apply_view(int nm) {
    static const int cols[] = { 0, 11, 20, 28, 40 }, rows[] = { 0, 11, 12, 18, 20 };
    int v = view_size;
    if (v == 1 && !nm) v = 0;                      /* own view only means something in network games */
    if (!nm && local_multi) { st_set_view(10, split_layout == 1 ? 26 : 11, split_layout == 2 ? 15 : 11); return; }   /* 3-4 players on one PC */
    if (!v && nm && nplayers > 2) v = 1;           /* 3-4 players: the split screen only shows bandits 1 and 2 */
    if (!v) { st_set_view(0, 11, 11); return; }
    int follow = nm ? me + 1 : 9;                  /* on one PC: only in 1-player games */
    st_set_view(follow, cols[v], rows[v]);
}
/* 3-4 players on one PC: step to the next (1) or previous (-1) layout */
static void next_layout(int dir) {
    int n = nplayers == 3 ? 3 : 2;
    split_layout = (split_layout + n + dir) % n;
    apply_view(net_mode);
}
static void net_title(SDL_Window *w) {
    char t[160];
    snprintf(t, sizeof t, "Time Bandit - %d-player network game (you are Bandit %d, %s)", nplayers, me + 1, net_transport());
    SDL_SetWindowTitle(w, t);
}
/* after a network problem, go back to the launcher if that's how we were started */
static void back_to_launcher(void) {
#ifdef _WIN32
    if (!from_launcher) return;
    char exe[MAX_PATH]; STARTUPINFOA si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (GetModuleFileNameA(NULL, exe, sizeof exe) &&
        CreateProcessA(exe, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
#endif
}
static void fail_box(const char *msg) {
    if (getenv("NETLOG")) fprintf(stderr, "[box] %s\n", msg);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Time Bandit", msg, NULL);
    if (net_mode) back_to_launcher();
}

/* ---------------- in-game menu (Esc) ---------------- */
#include "menufont.h"
enum { M_RESUME, M_SAVE, M_LOAD, M_VIEW, M_LAYOUT, M_FULL, M_VOL, M_PADS, M_CONTROLS, M_LAUNCHER, M_QUIT };
enum { MA_NONE, MA_CLOSE, MA_SAVE, MA_LOAD, MA_VIEW_NEXT, MA_VIEW_PREV, MA_LAYOUT_NEXT, MA_LAYOUT_PREV, MA_FULL, MA_LAUNCHER, MA_QUIT };
static int menu_open, menu_sel, menu_page;       /* page 0 = menu, 1 = controls, 2 = save slots, 3 = load slots */
static int slot_sel, menu_slot;
static int asg_bandit;                                    /* page 5: assigning gamepads, bandit being asked */
static SDL_JoystickID asg_new[5];
static int asg_count(void) { return local_multi ? nplayers : 2; }
static void asg_start(void) { menu_page = 5; asg_bandit = 1; for (int i = 0; i < 5; i++) asg_new[i] = -1; }
/* a gamepad pressed fire on the assignment page */
static void asg_pad(SDL_JoystickID id) {
    if (id != -2) for (int bd = 1; bd < asg_bandit; bd++) if (asg_new[bd] == id) return;   /* already given to an earlier bandit */
    asg_new[asg_bandit] = id;
    if (++asg_bandit > asg_count()) {
        for (int i = 0; i < 5; i++) assign_inst[i] = asg_new[i];
        assign_used = 1; open_pads(); menu_page = 0; menu_open = 0;   /* straight back to the game */
        flash_title("Time Bandit - gamepads assigned");
    }
}
static int volume = 100;                         /* percent */
static int g_fullscreen;
static int menu_items[12], menu_n;
static void menu_build(void) {
    menu_n = 0;
    menu_items[menu_n++] = M_RESUME;
    menu_items[menu_n++] = M_SAVE;
    menu_items[menu_n++] = M_LOAD;
    menu_items[menu_n++] = local_multi ? M_LAYOUT : M_VIEW;
    menu_items[menu_n++] = M_FULL;
    menu_items[menu_n++] = M_VOL;
    if (!net_mode) menu_items[menu_n++] = M_PADS;   /* network: every pad on this PC drives your bandit */
    menu_items[menu_n++] = M_CONTROLS;
#ifdef _WIN32
    menu_items[menu_n++] = M_LAUNCHER;
#endif
    menu_items[menu_n++] = M_QUIT;
    if (menu_sel >= menu_n) menu_sel = menu_n - 1;
}
static void menu_label(int id, char *b, size_t n) {
    switch (id) {
    case M_RESUME:   snprintf(b, n, "Resume"); break;
    case M_SAVE:     snprintf(b, n, net_mode == 2 ? "Save game  (host only)" : "Save game"); break;
    case M_LOAD:     snprintf(b, n, net_mode == 2 ? "Load game  (host only)" : "Load game"); break;
    case M_VIEW:     { static const char *s[] = { "Original", "Own view", "Full 20x12", "Large 28x18", "Wide 40x20" };
                       snprintf(b, n, "View:     < %s >", s[view_size]); break; }
    case M_LAYOUT:   snprintf(b, n, "Layout:   < %s >", split_layout == 2 ? "Side by side" : split_layout ? "Wide views" : "Classic split"); break;
    case M_FULL:     snprintf(b, n, "Fullscreen:  %s", g_fullscreen ? "On" : "Off"); break;
    case M_VOL:      snprintf(b, n, "Volume:   < %d%% >", volume); break;
    case M_PADS:     snprintf(b, n, "Assign gamepads"); break;
    case M_CONTROLS: snprintf(b, n, "Controls"); break;
    case M_LAUNCHER: snprintf(b, n, "Quit to launcher"); break;
    case M_QUIT:     snprintf(b, n, "Quit game"); break;
    }
}
/* a key while the menu is open; returns an action for main() to carry out */
static int menu_key(SDL_Scancode s) {
    if (menu_page == 5) {
        if (s == SDL_SCANCODE_ESCAPE || s == SDL_SCANCODE_BACKSPACE) menu_page = 0;     /* cancel: keep the old one */
        else if (s == SDL_SCANCODE_RETURN || s == SDL_SCANCODE_KP_ENTER || s == SDL_SCANCODE_SPACE) asg_pad(-2);  /* no gamepad */
        return MA_NONE;
    }
    if (menu_page == 2 || menu_page == 3) {                          /* picking a save slot */
        switch (s) {
        case SDL_SCANCODE_UP: case SDL_SCANCODE_W: case SDL_SCANCODE_KP_8: slot_sel = (slot_sel + NSLOTS - 1) % NSLOTS; return MA_NONE;
        case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: case SDL_SCANCODE_KP_2: slot_sel = (slot_sel + 1) % NSLOTS; return MA_NONE;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE:
            menu_slot = slot_sel + 1; { int a = menu_page == 2 ? MA_SAVE : MA_LOAD; menu_page = 0; return a; }
        case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_BACKSPACE: menu_page = 0; return MA_NONE;
        default: return MA_NONE;
        }
    }
    if (menu_page) { menu_page = 0; return MA_NONE; }              /* any key leaves the controls page */
    int id = menu_items[menu_sel], dir = 0;
    switch (s) {
    case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_BACKSPACE: return MA_CLOSE;
    case SDL_SCANCODE_UP: case SDL_SCANCODE_W: case SDL_SCANCODE_KP_8:
        menu_sel = (menu_sel + menu_n - 1) % menu_n; return MA_NONE;
    case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: case SDL_SCANCODE_KP_2:
        menu_sel = (menu_sel + 1) % menu_n; return MA_NONE;
    case SDL_SCANCODE_LEFT: case SDL_SCANCODE_A: case SDL_SCANCODE_KP_4: dir = -1; break;
    case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_D: case SDL_SCANCODE_KP_6: dir = 1; break;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE: dir = 2; break;
    default: return MA_NONE;
    }
    switch (id) {
    case M_VIEW:   return dir < 0 ? MA_VIEW_PREV : MA_VIEW_NEXT;
    case M_LAYOUT: return dir < 0 ? MA_LAYOUT_PREV : MA_LAYOUT_NEXT;
    case M_VOL:
        volume += dir < 0 ? -10 : 10;
        if (volume < 0) volume = 0;
        if (volume > 100) volume = dir == 2 ? 0 : 100;     /* Enter wraps round to 0 */
        return MA_NONE;
    case M_FULL:   return MA_FULL;
    }
    if (dir != 2) return MA_NONE;
    switch (id) {
    case M_RESUME: return MA_CLOSE;
    case M_SAVE: if (net_mode == 2) return MA_SAVE; menu_page = 2; slot_sel = cur_slot - 1; return MA_NONE;
    case M_LOAD: if (net_mode == 2) return MA_LOAD; menu_page = 3; slot_sel = cur_slot - 1; return MA_NONE;
    case M_CONTROLS: menu_page = 1; return MA_NONE;
    case M_PADS: asg_start(); return MA_NONE;
    case M_LAUNCHER: return MA_LAUNCHER;
    case M_QUIT: return MA_QUIT;
    }
    return MA_NONE;
}
static void mtext(uint32_t *px, int W, int H, int x, int y, const char *s, uint32_t col) {
    for (; *s; s++, x += MF_W) {
        int c = (unsigned char)*s; if (c < 32 || c > 126) c = '?';
        for (int r = 0; r < MF_H; r++) for (int b = 0; b < MF_W; b++)
            if (menu_font[c - 32][r] & (0x80 >> b)) {
                int xx = x + b, yy = y + r;
                if (xx >= 0 && xx < W && yy >= 0 && yy < H) px[yy * W + xx] = col;
            }
    }
}
static void mbox(uint32_t *px, int W, int H, int x0, int y0, int w, int h) {
    for (int y = y0; y < y0 + h; y++) for (int x = x0; x < x0 + w; x++) {
        if (x < 0 || x >= W || y < 0 || y >= H) continue;
        int edge = y == y0 || y == y0 + h - 1 || x == x0 || x == x0 + w - 1;
        px[y * W + x] = edge ? 0xFFC8A040u : 0xF0101828u;
    }
}
/* draws the menu over a copy of the picture */
static const uint32_t *menu_draw(const uint32_t *pix, int W, int H) {
    static uint32_t *buf; static size_t cap;
    if ((size_t)W * H > cap) { free(buf); cap = (size_t)W * H; buf = malloc(cap * 4); }
    if (!buf) return pix;
    for (size_t i = 0; i < (size_t)W * H; i++) buf[i] = 0xFF000000u | ((pix[i] >> 1) & 0x7F7F7F);
    static const char *ctl[] = {
        "CONTROLS",
        "",
        "Bandit 1  Arrows, Space/Ctrl     pad 1",
        "Bandit 2  Numpad 8 4 6 2, 0      pad 2",
        "Bandit 3  W A S D, Left Shift    pad 3",
        "Bandit 4  I J K L, Right Shift   pad 4",
        "          (3 and 4: 3-4 players on one PC)",
        "",
        "1 / 2     start a 1 / 2 player game",
        "P         pause (Space carries on)",
        "Esc       this menu   F5/F8 save/load",
        "F9        next view   F11  fullscreen",
        "Pad       Start = 1 or menu, Back = 2",
        "",
        "Any key to go back", NULL };
    if (menu_page == 5) {
        char l[80];
        int bw = 42 * MF_W + 16, bh = (asg_count() + 6) * MF_H + 16, x0 = (W - bw) / 2, y0 = (H - bh) / 2;
        if (bw > W - 4) { bw = W - 4; x0 = 2; }
        mbox(buf, W, H, x0, y0, bw, bh);
        mtext(buf, W, H, x0 + 8, y0 + 6, "ASSIGN GAMEPADS", 0xFFF0C050u);
        snprintf(l, sizeof l, "Bandit %d: press fire on its gamepad", asg_bandit);
        mtext(buf, W, H, x0 + 8, y0 + 6 + 2 * MF_H, l, 0xFFFFFFFFu);
        for (int bd = 1; bd <= asg_count(); bd++) {
            const char *who = bd >= asg_bandit ? "..." : asg_new[bd] == -2 ? "keyboard only" : NULL;
            char nm[64] = "";
            if (!who) { int i = pad_index_of(asg_new[bd]); const char *pn = i >= 0 ? SDL_GameControllerName(pads[i]) : NULL;
                        snprintf(nm, sizeof nm, "%s", pn ? pn : "gamepad"); who = nm; }
            snprintf(l, sizeof l, "Bandit %d   %.30s", bd, who);
            mtext(buf, W, H, x0 + 8, y0 + 6 + (3 + bd) * MF_H, l, bd == asg_bandit ? 0xFFFFFFFFu : 0xFFB8C0D0u);
        }
        mtext(buf, W, H, x0 + 8, y0 + bh - MF_H - 4, "Enter = no gamepad   Esc = cancel", 0xFF8890A0u);
        return buf;
    }
    if (menu_page == 2 || menu_page == 3) {
        int bw = 44 * MF_W + 16, bh = (NSLOTS + 3) * MF_H + 16, x0 = (W - bw) / 2, y0 = (H - bh) / 2;
        if (bw > W - 4) { bw = W - 4; x0 = 2; }
        mbox(buf, W, H, x0, y0, bw, bh);
        mtext(buf, W, H, x0 + 8, y0 + 6, menu_page == 2 ? "SAVE GAME - pick a slot" : "LOAD GAME - pick a slot", 0xFFF0C050u);
        for (int i = 0; i < NSLOTS; i++) {
            char l[96]; slot_info(i + 1, l, sizeof l);
            int y = y0 + 10 + (i + 1) * MF_H + 4;
            if (i == slot_sel)
                for (int yy = y - 1; yy < y + MF_H; yy++) for (int xx = x0 + 4; xx < x0 + bw - 4; xx++)
                    if (xx >= 0 && xx < W && yy >= 0 && yy < H) buf[yy * W + xx] = 0xFF305080u;
            mtext(buf, W, H, x0 + 10, y, l, i == slot_sel ? 0xFFFFFFFFu : 0xFFB8C0D0u);
        }
        mtext(buf, W, H, x0 + 8, y0 + bh - MF_H - 4, "Enter = choose   Esc = back", 0xFF8890A0u);
        return buf;
    }
    if (menu_page) {
        int n = 0, wmax = 0; while (ctl[n]) { int l = (int)strlen(ctl[n]); if (l > wmax) wmax = l; n++; }
        int bw = wmax * MF_W + 16, bh = n * MF_H + 12, x0 = (W - bw) / 2, y0 = (H - bh) / 2;
        mbox(buf, W, H, x0, y0, bw, bh);
        for (int i = 0; i < n; i++) mtext(buf, W, H, x0 + 8, y0 + 6 + i * MF_H, ctl[i], i == 0 ? 0xFFF0C050u : 0xFFE0E0E0u);
        return buf;
    }
    menu_build();
    int bw = 30 * MF_W + 16, bh = (menu_n + 2) * MF_H + 16, x0 = (W - bw) / 2, y0 = (H - bh) / 2;
    mbox(buf, W, H, x0, y0, bw, bh);
    mtext(buf, W, H, x0 + 8, y0 + 6, net_mode ? "TIME BANDIT   (game keeps running)" : "TIME BANDIT   (paused)", 0xFFF0C050u);
    for (int i = 0; i < menu_n; i++) {
        char l[64]; menu_label(menu_items[i], l, sizeof l);
        int y = y0 + 10 + (i + 1) * MF_H + 4;
        if (i == menu_sel) {
            for (int yy = y - 1; yy < y + MF_H; yy++) for (int xx = x0 + 4; xx < x0 + bw - 4; xx++)
                if (xx >= 0 && xx < W && yy >= 0 && yy < H) buf[yy * W + xx] = 0xFF305080u;
        }
        mtext(buf, W, H, x0 + 10, y, l, i == menu_sel ? 0xFFFFFFFFu : 0xFFB8C0D0u);
    }
    return buf;
}

int main(int argc, char **argv) {
    char *base = SDL_GetBasePath();
    char dir[1024]; snprintf(dir, sizeof dir, "%s", base ? base : "./");
    size_t dl = strlen(dir); if (dl && (dir[dl - 1] == '/' || dir[dl - 1] == '\\')) dir[dl - 1] = 0;
    char prg[1100], img[1100] = "", names[2048] = "", pname[64] = "";
    char join_host[256] = ""; int port = 26850, delay = 2, rb_window = 8, want_own = 0, rejoining = 0, start_frame = 0;
    /* online games: through the relay with a room code instead of an IP address */
    int online = 0; char room[16] = "", relay_url[512] = TB_RELAY_URL;
    if (getenv("TBRELAY")) snprintf(relay_url, sizeof relay_url, "%s", getenv("TBRELAY"));

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--host")) {
            net_mode = 1;
            if (i + 1 < argc && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') port = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--join") && i + 1 < argc) {
            net_mode = 2; snprintf(join_host, sizeof join_host, "%s", argv[++i]);
            char *c = strrchr(join_host, ':'); if (c) { port = atoi(c + 1); *c = 0; }
        } else if (!strcmp(argv[i], "--online")) {
            online = 1;
        } else if (!strcmp(argv[i], "--room") && i + 1 < argc) {
            online = 1; net_mode = 2; snprintf(room, sizeof room, "%s", argv[++i]);
        } else if (!strcmp(argv[i], "--relay") && i + 1 < argc) {
            snprintf(relay_url, sizeof relay_url, "%s", argv[++i]);
        } else if (!strcmp(argv[i], "--players") && i + 1 < argc) {
            nplayers = atoi(argv[++i]); if (nplayers < 2) nplayers = 2; if (nplayers > 4) nplayers = 4;
        } else if (!strcmp(argv[i], "--split") && i + 1 < argc) {
            const char *v = argv[++i];
            split_layout = !SDL_strcasecmp(v, "wide") ? 1 : !SDL_strcasecmp(v, "side") ? 2 : 0;
        } else if (!strcmp(argv[i], "--view") && i + 1 < argc) {
            const char *v = argv[++i];
            want_own = !SDL_strcasecmp(v, "own") ? 1 : !SDL_strcasecmp(v, "full") ? 2 : !SDL_strcasecmp(v, "large") ? 3 :
                       !SDL_strcasecmp(v, "wide") ? 4 : 0;
        } else if (!strcmp(argv[i], "--rollback") && i + 1 < argc) {
            rb_window = atoi(argv[++i]); if (rb_window < 0) rb_window = 0; if (rb_window > 30) rb_window = 30;
        } else if (!strcmp(argv[i], "--delay") && i + 1 < argc) {
            delay = atoi(argv[++i]); if (delay < 1) delay = 1; if (delay > 30) delay = 30;
        } else if (argv[i][0] != '-') snprintf(img, sizeof img, "%s", argv[i]);
    }
    int start_full = 0;
#ifdef _WIN32
    /* double-clicked (or an image dropped on the exe): show the launcher */
    if (argc == 1 || (argc == 2 && argv[1][0] != '-')) {
        launch_opts_t lo; memset(&lo, 0, sizeof lo);
        snprintf(lo.img, sizeof lo.img, "%s", img);
        lo.port = 26850; lo.delay = 2; lo.rollback = 8;
        snprintf(lo.relay, sizeof lo.relay, "%s", relay_url);
        if (!run_launcher(dir, &lo)) return 0;
        from_launcher = 1;
        snprintf(img, sizeof img, "%s", lo.img);
        net_mode = lo.mode; port = lo.port; delay = lo.delay; rb_window = lo.rollback;
        split_layout = lo.split_layout;
        if (lo.mode != 2) nplayers = lo.players < 2 ? 2 : lo.players > 4 ? 4 : lo.players;
        want_own = lo.own_view; start_full = lo.fullscreen;
        snprintf(join_host, sizeof join_host, "%s", lo.host);
        online = lo.online && lo.mode; snprintf(room, sizeof room, "%s", lo.room);
        if (lo.relay[0]) snprintf(relay_url, sizeof relay_url, "%s", lo.relay);
    }
#endif

    /* disk image: argument, or first *.stx / *.st next to the exe */
    if (!img[0]) {
#ifdef _WIN32
        static const char *pats[] = { "*.stx", "*.st", NULL };
        for (int i = 0; pats[i] && !img[0]; i++) {
            char pat[1100]; snprintf(pat, sizeof pat, "%s\\%s", dir, pats[i]);
            WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    size_t L = strlen(fd.cFileName);
                    int ok = (i == 0 && L > 4 && !SDL_strcasecmp(fd.cFileName + L - 4, ".stx")) ||
                             (i == 1 && L > 3 && !SDL_strcasecmp(fd.cFileName + L - 3, ".st"));
                    if (ok) { snprintf(img, sizeof img, "%s\\%s", dir, fd.cFileName); break; }
                } while (FindNextFileA(h, &fd));
                FindClose(h);
            }
        }
#endif
    }
    if (img[0]) {
        st_extract_files(img, dir, names, sizeof names);
        pick_prg(names, pname, sizeof pname);
    } else {
        const char *cand[] = { "BANDIT.TOS", "BANDIT.PRG", "TB.PRG", NULL };
        for (int i = 0; cand[i]; i++) { snprintf(prg, sizeof prg, "%s/%s", dir, cand[i]);
            if (file_exists(prg)) { snprintf(pname, sizeof pname, "%s", cand[i]); break; } }
    }
    snprintf(prg, sizeof prg, "%s/%s", dir, pname);
    if (!pname[0] || !file_exists(prg)) {
        fail_box("Couldn't find the Time Bandit v2.0 disk image (.stx) next to TimeBandit.exe.");
        return 1;
    }
    uint32_t disk_crc = img[0] ? crc32_file(img) : 0;
    if (net_mode && !img[0]) { fail_box("Network play needs the Time Bandit v2.0 disk image (.stx) next to TimeBandit.exe."); return 1; }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0) return 1;
    st_set_log(0);

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    int ww = ST_W * 3, wh = ST_H * 3 * 6 / 5;
#ifdef _WIN32
    { HDC dc = GetDC(NULL); int dpi = GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(NULL, dc);
      if (dpi > 96) { ww = ww * dpi / 96; wh = wh * dpi / 96; }
      SDL_DisplayMode dm;
      if (!SDL_GetDesktopDisplayMode(0, &dm) && (ww > dm.w * 9 / 10 || wh > dm.h * 9 / 10)) {
          double k = (double)dm.h * 0.85 / wh; ww = (int)(ww * k); wh = (int)(wh * k); } }
#endif
    SDL_Window *win = SDL_CreateWindow("Time Bandit   (Esc = menu)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       ww, wh, SDL_WINDOW_RESIZABLE);
#ifdef _WIN32
    { HICON ic = LoadIconA(GetModuleHandle(NULL), MAKEINTRESOURCEA(1));
      SDL_SysWMinfo wi; SDL_VERSION(&wi.version);
      if (ic && SDL_GetWindowWMInfo(win, &wi)) {
          SendMessage(wi.info.win.window, WM_SETICON, ICON_BIG, (LPARAM)ic);
          SendMessage(wi.info.win.window, WM_SETICON, ICON_SMALL, (LPARAM)ic); } }
#endif
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    SDL_RenderSetLogicalSize(ren, 1280, 960);
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, ST_W, ST_H);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255); SDL_RenderClear(ren); SDL_RenderPresent(ren);
    g_win = win; save_disk_crc = disk_crc;
    if (start_full) SDL_SetWindowFullscreen(win, SDL_WINDOW_FULLSCREEN_DESKTOP);
    snprintf(save_path, sizeof save_path, "%s/TimeBandit.sav", dir);
    snprintf(save_dir, sizeof save_dir, "%s", dir);
    snprintf(nsave_path, sizeof nsave_path, "%s/TimeBandit-net.sav", dir);

    /* ---------------- network handshake ---------------- */
    char hs_path[1200]; snprintf(hs_path, sizeof hs_path, "%s/TIMELORD.HS", dir);
    if (net_mode) {
        if (net_init()) { fail_box("Networking could not be started."); return 1; }
        uint32_t dcrc = disk_crc;
        char title[512];
        if (net_mode == 1) {
            me = 0;
            char ips[256] = "";
            if (online) {
                static const char cc[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   /* no 0/O, 1/I */
                int r = -1;
                srand((unsigned)(SDL_GetPerformanceCounter() ^ (uintptr_t)&r));
                for (int tries = 0; tries < 4; tries++) {
                    for (int i = 0; i < 5; i++) room[i] = cc[rand() % 32];
                    room[5] = 0;
                    if (getenv("TBROOM") && !tries) snprintf(room, sizeof room, "%s", getenv("TBROOM"));   /* tests */
                    SDL_SetWindowTitle(win, "Time Bandit - connecting to the relay..."); SDL_PumpEvents();
                    r = net_relay_host(relay_url, room, 10000);
                    if (r != 409) break;                         /* 409: that code is taken, pick another */
                }
                if (r) { char m[400]; snprintf(m, sizeof m, "Couldn't start an online game: %s", net_relay_error()); fail_box(m); return 1; }
                SDL_SetClipboardText(room);
            } else {
                if (net_listen(port)) { fail_box("Couldn't open the network port. Is another copy already hosting?"); return 1; }
                net_local_ips(ips, sizeof ips);
            }
            for (int joined = 0; joined < nplayers - 1; ) {
                if (online)
                    if (wrongver_at && SDL_GetTicks() - wrongver_at < 6000)
                        snprintf(title, sizeof title, "Time Bandit - a player with a different version of TimeBandit.exe tried to join");
                    else
                    snprintf(title, sizeof title, "Time Bandit - ROOM CODE %s (copied) - waiting for %d more player%s",
                             room, nplayers - 1 - joined, nplayers - 1 - joined == 1 ? "" : "s");
                else
                    if (wrongver_at && SDL_GetTicks() - wrongver_at < 6000)
                        snprintf(title, sizeof title, "Time Bandit - a player with a different version of TimeBandit.exe tried to join");
                    else
                    snprintf(title, sizeof title, "Time Bandit - waiting for %d more player%s on port %d   (your IP: %s)",
                             nplayers - 1 - joined, nplayers - 1 - joined == 1 ? "" : "s", port, ips[0] ? ips : "?");
                SDL_SetWindowTitle(win, title);
                SDL_Event e;
                while (SDL_PollEvent(&e)) if (e.type == SDL_QUIT || (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_F12)) {
                    net_close(); SDL_Quit(); back_to_launcher(); return 0; }
                SDL_RenderClear(ren); SDL_RenderPresent(ren);
                int r = net_accept_poll(50);
                if (r < 0) { fail_box("Network error while waiting for the other players."); return 1; }
                if (!r) continue;
                int k = r - 1;
                uint8_t t, b[8192]; uint16_t l; int rr = 0;
                for (int tries = 0; tries < 200 && (rr = net_recv_from(k, &t, b, &l, 50)) == 0; tries++) { SDL_PumpEvents(); }
                if (rr != 1 || t != MSG_HELLO || l < 12 || memcmp(b, "TBN4", 4) || rd32le(b + 8) != st_game_build()) {
                    uint8_t w[15] = { 2 }; wr32le(w + 11, st_game_build());
                    net_send_to(k, MSG_WELCOME, w, 15);                            /* "wrong version", and ours */
                    net_close_conn(k);
                    wrongver_at = SDL_GetTicks();
                    continue;                                                      /* keep waiting for the right one */
                }
                if (k != joined) { fail_box("Network error while players were joining."); return 1; }
                uint32_t ccrc = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24;
                uint8_t w[11 + 4096];
                w[0] = ccrc == dcrc ? 0 : 1; w[1] = (uint8_t)delay;
                memcpy(w + 2, &dcrc, 4);
                /* send our high-score table so all games start identical */
                FILE *hf = fopen(hs_path, "rb"); int hl = 0;
                if (hf) { hl = (int)fread(w + 11, 1, 4096, hf); fclose(hf); }
                w[6] = hl & 0xFF; w[7] = hl >> 8; w[8] = (uint8_t)rb_window; w[9] = (uint8_t)(k + 1); w[10] = (uint8_t)nplayers;
                net_send_to(k, MSG_WELCOME, w, 11 + hl);
                if (ccrc != dcrc) { net_close_conn(k); continue; }                 /* they get told; we keep waiting */
                joined++;
            }
            /* keep listening: a player who drops out can rejoin */
            for (int k = 0; k < nplayers - 1; k++) net_send_to(k, MSG_START, "", 0);
        } else {
            if (online) {
                for (char *p = room; *p; p++) *p = (char)toupper((unsigned char)*p);
                snprintf(title, sizeof title, "Time Bandit - joining room %s ...", room);
                SDL_SetWindowTitle(win, title); SDL_PumpEvents();
                int r = net_relay_join(relay_url, room, 10000);
                if (r == 404) { fail_box("No game is waiting with that room code. Check the code with the host."); return 1; }
                if (r == 409) { fail_box("That game already has every player it needs."); return 1; }
                if (r) { char m[400]; snprintf(m, sizeof m, "Couldn't reach the online relay: %s", net_relay_error()); fail_box(m); return 1; }
            } else {
            snprintf(title, sizeof title, "Time Bandit - connecting to %s:%d ...", join_host, port);
            SDL_SetWindowTitle(win, title); SDL_PumpEvents();
            if (net_connect(join_host, port, 10000)) { fail_box("Couldn't connect to the host. Check the IP address, that they're hosting, and the firewall."); return 1; }
            }
            uint8_t h[12] = { 'T', 'B', 'N', '4' }; memcpy(h + 4, &dcrc, 4); wr32le(h + 8, st_game_build());
            net_send(MSG_HELLO, h, 12);
            uint8_t t, b[8192]; uint16_t l; int r = 0;
            for (int tries = 0; tries < 200 && (r = net_recv(&t, b, &l, 50)) == 0; tries++) { SDL_PumpEvents(); }
            if (r == 1 && t == MSG_WELCOME && l >= 1 && b[0] == 2) {
                char m[400];
                if (l >= 15) snprintf(m, sizeof m, "The host has a different version of TimeBandit.exe (theirs: %08X, yours: %08X).\n\n"
                                      "Everyone in a network game needs the same version. The version is shown in the launcher's title bar.",
                                      (unsigned)rd32le(b + 11), (unsigned)st_game_build());
                else snprintf(m, sizeof m, "The host has a different (older) version of TimeBandit.exe.\n\nEveryone in a network game needs the same version.");
                fail_box(m); return 1;
            }
            if (r != 1 || t != MSG_WELCOME || l < 11) { fail_box("The host didn't answer."); return 1; }
            if (b[0]) { fail_box("The host is using a different disk image. Everyone needs the same Time Bandit v2.0 .stx file."); return 1; }
            if (b[0] == 3) { fail_box("That game is already running and every bandit has a player."); return 1; }
            delay = b[1]; rb_window = b[8]; me = b[9]; nplayers = b[10] & 0x7F; rejoining = (b[10] & 0x80) != 0;
            if (me < 1 || me >= nplayers || nplayers > MAXP) { fail_box("The host sent something this version doesn't understand."); return 1; }
            int hl = b[6] | b[7] << 8;
            /* play on a copy of the host's high-score table; ours stays untouched */
            snprintf(hs_path, sizeof hs_path, "%s/TIMELORD.NET", dir);
            remove(hs_path);
            if (hl) { FILE *hf = fopen(hs_path, "wb"); if (hf) { fwrite(b + 11, 1, hl, hf); fclose(hf); } }
            st_set_file_alias("TIMELORD.HS", hs_path);
            /* wait for the rest of the players */
            snprintf(title, sizeof title, "Time Bandit - you are Bandit %d; waiting for the other players to join...", me + 1);
            SDL_SetWindowTitle(win, title);
            for (; !rejoining;) {
                SDL_Event e;
                while (SDL_PollEvent(&e)) if (e.type == SDL_QUIT || (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_F12)) {
                    net_send(MSG_BYE, "", 0); net_close(); SDL_Quit(); back_to_launcher(); return 0; }
                SDL_RenderClear(ren); SDL_RenderPresent(ren);
                r = net_recv(&t, b, &l, 50);
                if (r < 0 || (r == 1 && t == MSG_BYE)) { fail_box("The host closed the game before it started."); return 1; }
                if (r == 1 && t == MSG_START) break;
            }
        }
        net_title(win);
        for (int p = 0; p < MAXP; p++) for (int i = 0; i < RING; i++) {
            pin[p][i].frame = used_in[p][i].frame = -1; rem_crc_frame[p][i] = -1; }
        for (int i = 0; i < RING; i++) loc_crc_frame[i] = -1;
        for (int p = 0; p < nplayers; p++) {
            for (int f = 0; f < delay; f++) {   /* the first <delay> frames carry no input */
                pin[p][f].frame = f; pin[p][f].nk = 0; pin[p][f].joy = 0; }
            conf[p] = delay - 1;
        }
        for (int i = 0; i < SNAPS; i++) { snap[i] = malloc(st_state_max()); snap_frame[i] = -1; }
        g_delay = delay; g_rb = rb_window; g_dcrc = dcrc; snprintf(g_hs_path, sizeof g_hs_path, "%s", hs_path);
        lag_ms = getenv("NETLAG") ? atoi(getenv("NETLAG")) : 0;
        if (rejoining) {               /* the host sends the game as it is at a frame R, then everyone's inputs */
            SDL_SetWindowTitle(win, "Time Bandit - rejoining the game...");
            Uint32 t0 = SDL_GetTicks();
            while (!nload_hdr) {
                if (pump_net(20) < 0 || net_remote_gone || SDL_GetTicks() - t0 > 30000) { fail_box("Couldn't rejoin: lost the connection to the host."); return 1; }
                SDL_PumpEvents();
            }
            start_frame = nload_frame;           /* the main loop loads the state at this frame */
            for (int f = start_frame; f < start_frame + delay; f++) {
                input_t *in = &pin[me][f % RING]; memset(in, 0, sizeof *in); in->frame = f; }
            conf[me] = start_frame + delay - 1;
        }
    }

    if (st_init(prg, dir, img[0] ? img : NULL)) { fail_box("Failed to load the game program."); return 1; }
    if (nplayers > 2 && net_mode != 2 && !net_mode) local_multi = 1;
    if (split_layout == 2 && nplayers != 3) split_layout = 0;      /* side by side is for 3 players */
    if ((net_mode || local_multi) && nplayers > 2) st_set_four_players(nplayers);
    view_size = want_own;
    apply_view(net_mode);

    SDL_AudioSpec want = { 0 }, have;
    want.freq = 44100; want.format = AUDIO_S16SYS; want.channels = 1; want.samples = 1024;
    SDL_AudioDeviceID adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (adev) SDL_PauseAudioDevice(adev, 0);
    int rate = adev ? have.freq : 44100;

    /* optional automated input for testing: NETAUTO=1 */
    int autotest = getenv("NETAUTO") != NULL;
    int stop_at = getenv("NETFRAMES") ? atoi(getenv("NETFRAMES")) : -1;
    int nopace = getenv("NETFAST") != NULL;

    /* test hook: VPADS=n attaches n virtual gamepads; VPADBTN="frame:pad:button:down,..." presses
     * their buttons, VPADAXIS="frame:pad:axis:value,..." moves their sticks */
    static int vpad_dev[4] = { -1, -1, -1, -1 };
    if (getenv("VPADS")) {
        for (int i = 0; i < atoi(getenv("VPADS")) && i < 4; i++)
            vpad_dev[i] = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
        SDL_PumpEvents();
    }
    open_pads();
    if (local_multi) {
        char t[200];
        snprintf(t, sizeof t, "Time Bandit - %d players: arrows+Space, numpad, WASD+LShift, IJKL+RShift (or gamepads 1-4); press 2 to start",
                 nplayers);
        SDL_SetWindowTitle(win, t);
    }
    Uint64 freq = SDL_GetPerformanceFrequency(), next = SDL_GetPerformanceCounter();
    const double frame_t = 1.0 / 50.0;
    int running = 1, fullscreen = start_full, warned = 0;
    SDL_Scancode pending_menu_key = SDL_SCANCODE_UNKNOWN;
    double sample_acc = 0;
    for (int frame = start_frame; running && !st_quit_requested(); frame++) {
        SDL_Event e;
        if (getenv("KEYTEST")) {   /* test hook: "frame:scancode:down,..." fakes SDL key events */
            const char *p = getenv("KEYTEST");
            while (*p) { int f, s, d, n = 0;
                if (sscanf(p, "%d:%d:%d%n", &f, &s, &d, &n) != 3) break;
                if (f == frame) { SDL_Event k; memset(&k, 0, sizeof k); k.type = d ? SDL_KEYDOWN : SDL_KEYUP;
                    k.key.keysym.scancode = (SDL_Scancode)s; SDL_PushEvent(&k); }
                p += n; if (*p == ',') p++; }
        }
        for (int pass = 0; pass < 2; pass++) {
            const char *p = getenv(pass ? "VPADAXIS" : "VPADBTN");
            while (p && *p) { int f, pd, bt, v, n = 0;
                if (sscanf(p, "%d:%d:%d:%d%n", &f, &pd, &bt, &v, &n) != 4) break;
                if (f == frame && pd >= 0 && pd < 4 && vpad_dev[pd] >= 0) {
                    SDL_Joystick *j = SDL_JoystickFromInstanceID(SDL_JoystickGetDeviceInstanceID(vpad_dev[pd]));
                    if (!j) for (int i = 0; i < 4; i++) if (pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) == SDL_JoystickGetDeviceInstanceID(vpad_dev[pd])) j = SDL_GameControllerGetJoystick(pads[i]);
                    if (j) { if (pass) SDL_JoystickSetVirtualAxis(j, bt, (Sint16)v); else SDL_JoystickSetVirtualButton(j, bt, (Uint8)v); }
                }
                p += n; if (*p == ',') p++; }
        }
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = 0;
            else if (e.type == SDL_CONTROLLERDEVICEADDED || e.type == SDL_CONTROLLERDEVICEREMOVED) open_pads();
            else if (e.type == SDL_CONTROLLERBUTTONDOWN || e.type == SDL_CONTROLLERBUTTONUP) {
                int down = e.type == SDL_CONTROLLERBUTTONDOWN;
                if (menu_open) {                     /* the menu with a gamepad: d-pad, A = select, B/Start = close */
                    if (!down) continue;
                    if (menu_page == 5) {
                        int bt = e.cbutton.button;
                        if (bt == SDL_CONTROLLER_BUTTON_A || bt == SDL_CONTROLLER_BUTTON_B || bt == SDL_CONTROLLER_BUTTON_X) asg_pad(e.cbutton.which);
                        continue;
                    }
                    SDL_Scancode k = SDL_SCANCODE_UNKNOWN;
                    switch (e.cbutton.button) {
                    case SDL_CONTROLLER_BUTTON_DPAD_UP: k = SDL_SCANCODE_UP; break;
                    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: k = SDL_SCANCODE_DOWN; break;
                    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: k = SDL_SCANCODE_LEFT; break;
                    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: k = SDL_SCANCODE_RIGHT; break;
                    case SDL_CONTROLLER_BUTTON_A: k = SDL_SCANCODE_RETURN; break;
                    case SDL_CONTROLLER_BUTTON_B: case SDL_CONTROLLER_BUTTON_START: k = SDL_SCANCODE_ESCAPE; break;
                    }
                    if (k != SDL_SCANCODE_UNKNOWN) { pending_menu_key = k; }
                    continue;
                }
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_START && down && st_bandits_in_play()) {
                    menu_open = 1; menu_page = 0; continue; }
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_START) push_key(0x02, down);
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK)  push_key(0x03, down);
            }
            else if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) {
                int down = e.type == SDL_KEYDOWN;
                SDL_Scancode s = e.key.keysym.scancode;
                if (menu_open) { if (down) pending_menu_key = s; continue; }
                if (down && s == SDL_SCANCODE_ESCAPE) {
                    menu_open = 1; menu_page = 0; menu_sel = 0;
                    memset(kjoy, 0, sizeof kjoy);                /* let go of everything */
                    continue;
                }
                if (down && (s == SDL_SCANCODE_F11 || (s == SDL_SCANCODE_RETURN && (e.key.keysym.mod & KMOD_ALT)))) {
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(win, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                    continue;
                }
                if (down && s == SDL_SCANCODE_F12) { running = 0; continue; }
                if (down && s == SDL_SCANCODE_F9 && local_multi) {
                    next_layout(1);
                    flash_title(split_layout == 2 ? "Time Bandit - split screen: side by side, status underneath (F9 = next)" :
                                split_layout ? "Time Bandit - split screen: wide views, status underneath (F9 = next)"
                                             : "Time Bandit - split screen: status beside each view (F9 = next)");
                    continue;
                }
                if (down && s == SDL_SCANCODE_F9) {
                    view_size = (view_size + 1) % 5;
                    if (view_size == 1 && !net_mode) view_size = 2;
                    if (view_size == 0 && net_mode && nplayers > 2) view_size = 1;
                    apply_view(net_mode);
                    char t[160];
                    if (view_size && !st_own_view_supported()) snprintf(t, sizeof t, "Time Bandit - bigger views need the Time Bandit v2.0 disk image (.stx)");
                    else snprintf(t, sizeof t, "Time Bandit - %s (F9 = next)%s", view_names[view_size],
                                  (!net_mode && view_size) ? " - applies to 1-player games" : "");
                    flash_title(t);
                    continue;
                }
                if (down && (s == SDL_SCANCODE_F5 || s == SDL_SCANCODE_F8)) {
                    if (net_mode) { if (s == SDL_SCANCODE_F5) net_save_request(frame, delay, rb_window, cur_slot); else net_load_request(frame, delay, rb_window, cur_slot); }
                    else if (s == SDL_SCANCODE_F5) save_state_file(cur_slot); else load_state_file(cur_slot);
                    continue;
                }
                if (e.key.repeat) continue;
                if (joy_key(s, down)) continue;
                /* Q abandons the game at once in the original; only let it through when nobody is
                 * playing (title screen, high-score names), so it can't end a game by accident */
                if (s == SDL_SCANCODE_Q && st_bandits_in_play()) {
                    if (down) flash_title("Time Bandit - Q (abandon game) is disabled while playing");
                    continue;
                }
                int sc = st_scancode(s);
                if (sc) push_key(sc, down);
            }
        }
        if (!running) break;
        if (pending_menu_key != SDL_SCANCODE_UNKNOWN) {
            menu_build();
            int a = menu_key(pending_menu_key);
            pending_menu_key = SDL_SCANCODE_UNKNOWN;
            switch (a) {
            case MA_CLOSE: menu_open = 0; break;
            case MA_SAVE: menu_open = 0;
                if (net_mode) net_save_request(frame, delay, rb_window, menu_slot); else save_state_file(menu_slot); break;
            case MA_LOAD: menu_open = 0;
                if (net_mode) net_load_request(frame, delay, rb_window, menu_slot); else load_state_file(menu_slot); break;
            case MA_VIEW_NEXT: case MA_VIEW_PREV:
                for (int tries = 0; tries < 5; tries++) {
                    view_size = (view_size + (a == MA_VIEW_NEXT ? 1 : 4)) % 5;
                    if (view_size == 1 && !net_mode) continue;
                    if (view_size == 0 && net_mode && nplayers > 2) continue;
                    break;
                }
                apply_view(net_mode); break;
            case MA_LAYOUT_NEXT: next_layout(1); break;
            case MA_LAYOUT_PREV: next_layout(-1); break;
            case MA_FULL: fullscreen = !fullscreen;
                SDL_SetWindowFullscreen(win, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0); break;
            case MA_LAUNCHER: from_launcher = 1; back_to_launcher(); running = 0; break;
            case MA_QUIT: running = 0; break;
            }
            if (!running) break;
        }
        g_fullscreen = fullscreen;
        poll_pads();
        if (menu_open) memset(pjoy, 0, sizeof pjoy);        /* no bandit moves while the menu is up */

        if (autotest) {   /* deterministic per-side pseudo input */
            uint32_t x = (uint32_t)(frame / 25) * 2654435761u ^ (uint32_t)me * 0x9E3779B9u;
            uint8_t j = (uint8_t)("\x01\x02\x04\x08\x05\x09\x06\x0a"[(x >> 7) & 7] | ((x >> 20) & 1 ? 0x80 : 0));
            kjoy[1] = frame > 400 ? j : 0;
            if (net_mode != 2 && frame == 300) push_key(0x03, 1);   /* host presses "2" (two players) */
            if (net_mode != 2 && frame == 305) push_key(0x03, 0);
        }

        if (!net_mode) {
            for (int i = 0; i < npend; i++) st_key(pend_keys[i] & 0x7F, !(pend_keys[i] & 0x80));
            npend = 0;
            route_joys(kjoy[1] | pjoy[1], kjoy[0] | pjoy[0]);
            if (local_multi) { st_joy_ext(2, kjoy[2] | pjoy[2]); st_joy_ext(3, kjoy[3] | pjoy[3]); }
        } else {
            cur_frame = frame;
            /* queue our input for frame + delay and send it right away */
            input_t *li = &pin[me][(frame + delay) % RING];
            li->frame = frame + delay;
            li->joy = kjoy[0] | kjoy[1] | pjoy[0] | pjoy[1] | pjoy[2] | pjoy[3];
            li->nk = npend > 32 ? 32 : npend;
            memcpy(li->keys, pend_keys, li->nk);
            memmove(pend_keys, pend_keys + li->nk, npend - li->nk); npend -= li->nk;
            conf[me] = frame + delay;
            int my_adv = frame - (min_remote_conf() - delay);
            send_input(li, my_adv);
            net_flush(frame);                     /* relay: sends every other frame, two inputs at a time */
            if (pump_net(0) < 0 || net_remote_gone) running = 0;

            /* never guess further ahead than the rollback window: wait instead */
            Uint32 waited = SDL_GetTicks(); int stalled = 0;
            while (running && frame - min_remote_conf() > rb_window) {
                stalled = 1;
                net_flush(1);                     /* waiting: don't hold anything back */
                if (pump_net(2) < 0 || net_remote_gone) { running = 0; break; }
                host_rejoin_poll(frame, delay, rb_window);
                SDL_PumpEvents();
                /* host: a player who has held everyone up for 5 seconds is dropped (they can rejoin) */
                if (net_mode == 1 && SDL_GetTicks() - waited > 5000) {
                    int m = min_remote_conf();
                    for (int k = 0; k < nplayers - 1; k++)
                        if (conn_live[k] && !conn_pending[k] && !gone_now(k + 1) && conf[k + 1] == m) {
                            net_send_to(k, MSG_BYE, "L", 1);
                            host_player_dropped(k);
                        }
                    waited = SDL_GetTicks();
                }
                if (SDL_GetTicks() - waited > 15000) { running = 0; break; }
                if (SDL_GetTicks() - waited > 300) SDL_SetWindowTitle(win, "Time Bandit - waiting for the other players...");
            }
            if (stalled) stat_stalls++;
            if (!running) {
                fail_box(net_lagged_out ? "Your connection fell too far behind, so the host dropped you from the game. You can rejoin it from the launcher."
                         : net_remote_gone ? "A player left the game." : "Lost connection to the other players.");
                break;
            }
            if (SDL_GetTicks() - waited > 300 && !msg_until) net_title(win);

            /* a guess turned out wrong: rewind to that frame and replay up to now */
            if (rollback_from >= 0 && rollback_from < frame) {
                int g0 = rollback_from; rollback_from = -1;
                int s0 = g0 % SNAPS;
                if (snap_frame[s0] == g0 && frame - g0 < SNAPS) {
                    st_load_state(snap[s0], snap_len[s0]);
                    stat_rollbacks++;
                    st_own_view_suspend(1);
                    for (int g = g0; g < frame; g++) {
                        int s = g % SNAPS;
                        if (g > g0 && g == nload_frame && nload_state) st_load_state(nload_state, nload_state_len);
                        if (g > g0) { snap_len[s] = st_save_state(snap[s], st_state_max()); snap_frame[s] = g; }
                        apply_frame_inputs(g);
                        st_run_frame(); st_audio_discard();
                        stat_resim++;
                    }
                    st_own_view_suspend(0);
                }
            }
            rollback_from = -1;

            /* a loaded network save takes over at its frame (wait for the data if needed) */
            if (frame == nload_frame) {
                Uint32 t0 = SDL_GetTicks(); int r;
                while ((r = net_load_ready()) == 0 && running) {
                    if (pump_net(5) < 0 || net_remote_gone || SDL_GetTicks() - t0 > 30000) { running = 0; break; }
                    SDL_PumpEvents();
                    SDL_SetWindowTitle(win, "Time Bandit - receiving the saved game...");
                }
                if (!running) { fail_box("Lost connection while loading the saved game."); break; }
                if (r < 0 || st_load_state(nload_state, nload_state_len)) { fail_box("The saved game didn't arrive intact."); running = 0; break; }
                flash_title("Time Bandit - saved network game loaded");
                if (getenv("NETLOG")) fprintf(stderr, "[p%d] loaded at frame %d ramcrc %08x\n", me + 1, frame, st_ram_crc(nload_state));
            }
            if (nload_frame >= 0 && frame > nload_frame + SNAPS) {   /* rollbacks can't reach it any more */
                nload_frame = -1; free(nload_state); nload_state = NULL; nload_hdr = 0; nload_got = 0;
            }
            /* snapshot, then run this frame with the best inputs we have */
            { int s = frame % SNAPS; snap_len[s] = st_save_state(snap[s], st_state_max()); snap_frame[s] = frame; }
            apply_frame_inputs(frame);
        }

        int paused_by_menu = menu_open && !net_mode;
        if (!paused_by_menu) st_run_frame();

        if (net_mode) { net_save_poll(frame); host_rejoin_poll(frame, delay, rb_window); }
        /* desync check on frames whose inputs are confirmed on both sides */
        if (net_mode) {
            static int next_chk = CRC_EVERY;
            while (next_chk <= frame && next_chk <= min_remote_conf() + 1) {
                int s = next_chk % SNAPS;
                if (snap_frame[s] == next_chk) {
                    uint32_t c = st_ram_crc(snap[s]);
                    int slot = (next_chk / CRC_EVERY) % RING;
                    loc_crc[slot] = c; loc_crc_frame[slot] = next_chk;
                    uint8_t cb[9] = { (uint8_t)me, (uint8_t)next_chk, (uint8_t)(next_chk >> 8), (uint8_t)(next_chk >> 16), (uint8_t)(next_chk >> 24),
                                      (uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16), (uint8_t)(c >> 24) };
                    send_all(MSG_CRC, cb, 9);
                    if (getenv("NETLOG")) fprintf(stderr, "[p%d] frame %d crc %08x\n", me + 1, next_chk, c);
                }
                next_chk += CRC_EVERY;
            }
        }
        if (net_mode) for (int p = 0; p < nplayers; p++) if (p != me) for (int i = 0; i < RING; i++)
            if (loc_crc_frame[i] >= 0 && loc_crc_frame[i] == rem_crc_frame[p][i]) {
                if (loc_crc[i] != rem_crc[p][i]) net_desync = 1;
                rem_crc_frame[p][i] = -1;
            }
        if (net_desync && !warned) {
            warned = 1;
            SDL_SetWindowTitle(win, "Time Bandit - OUT OF SYNC (restart all the games)");
            if (getenv("NETLOG")) fprintf(stderr, "DESYNC detected\n");
        }
        if (getenv("NETSHOT") && frame % atoi(getenv("NETSHOT")) == 0 && frame) {
            char nm[64]; snprintf(nm, sizeof nm, "shot_%05d.ppm", frame);
            FILE *o = fopen(nm, "wb");
            int sw, sh; const uint32_t *fb = st_display_framebuffer2(&sw, &sh);
            if (menu_open) fb = menu_draw(fb, sw, sh);
            if (o) { fprintf(o, "P6\n%d %d\n255\n", sw, sh);
                for (int i = 0; i < sw * sh; i++) { uint8_t p[3] = { (uint8_t)(fb[i] >> 16), (uint8_t)(fb[i] >> 8), (uint8_t)fb[i] }; fwrite(p, 1, 3, o); }
                fclose(o); }
        }
        if (getenv("SAVETEST")) {
            if (frame == 500) { save_state_file(1); fprintf(stderr, "crc at save %08x\n", st_state_crc()); }
            if (frame == 900) { fprintf(stderr, "crc before load %08x\n", st_state_crc()); load_state_file(1); fprintf(stderr, "crc after load %08x\n", st_state_crc()); }
        }
        if (msg_until && SDL_GetTicks() > msg_until) {
            msg_until = 0;
            if (net_mode) net_title(win); else SDL_SetWindowTitle(win, "Time Bandit   (Esc = menu)");
        }
        if (stop_at >= 0 && frame >= stop_at) break;

        sample_acc += rate * frame_t;
        int ns = (int)sample_acc; sample_acc -= ns;
        static int16_t abuf[4096];
        if (ns > 4096) ns = 4096;
        if (paused_by_menu) memset(abuf, 0, (size_t)ns * 2);
        else st_audio(abuf, ns, rate);
        if (volume < 100) for (int i = 0; i < ns; i++) abuf[i] = (int16_t)(abuf[i] * volume / 100);
        if (adev && SDL_GetQueuedAudioSize(adev) < (Uint32)(rate / 10) * 2)
            SDL_QueueAudio(adev, abuf, ns * 2);

        {
            int fw, fh; const uint32_t *pix = st_display_framebuffer2(&fw, &fh);
            static int tw = ST_W, th = ST_H;
            if (fw != tw || fh != th) {
                SDL_DestroyTexture(tex);
                tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, fw, fh);
                tw = fw; th = fh;
                SDL_RenderSetLogicalSize(ren, fw * 4, fh * 4 * 6 / 5);   /* ST pixels are slightly tall */
                if (!(SDL_GetWindowFlags(win) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MAXIMIZED))) {
                    int cw, chh; SDL_GetWindowSize(win, &cw, &chh);
                    SDL_DisplayMode dm; int nh = (int)((double)cw * fh * 1.2 / fw), nw = cw;
                    if (!SDL_GetDesktopDisplayMode(0, &dm) && nh > dm.h * 9 / 10) { nh = dm.h * 9 / 10; nw = (int)((double)nh * fw / (fh * 1.2)); }
                    SDL_SetWindowSize(win, nw, nh);
                }
            }
            if (menu_open) pix = menu_draw(pix, fw, fh);
            SDL_UpdateTexture(tex, NULL, pix, fw * 4);
        }
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);

        if (net_mode && frame % 10 == 0) {
            int my_adv = frame - (min_remote_conf() - delay), sum = 0;
            int cnt = 0;
            for (int p = 0; p < nplayers; p++) if (p != me && !gone_now(p)) { sum += adv_of[p]; cnt++; }
            if (cnt && (my_adv - sum / cnt) / 2 >= 1) next += (Uint64)(frame_t * freq / 2);   /* slow down slightly */
        }
        if (nopace) continue;
        next += (Uint64)(frame_t * freq);
        Uint64 now = SDL_GetPerformanceCounter();
        if (now < next) SDL_Delay((Uint32)((next - now) * 1000 / freq));
        else if (now - next > freq / 5) next = now;
    }
    if (getenv("NETLOG") && net_mode) fprintf(stderr, "[p%d] transport %s\n", me + 1, net_transport());
    if (net_mode) { send_all(MSG_BYE, "", 0); SDL_Delay(100); net_close(); }
    if (getenv("NETLOG") && net_mode) fprintf(stderr, "[p%d] end, desync=%d rollbacks=%d resim_frames=%d stalls=%d\n",
        me + 1, net_desync, stat_rollbacks, stat_resim, stat_stalls);
    SDL_Quit();
    return 0;
}
