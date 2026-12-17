/* Headless runner: tbhl <TB.PRG> <datadir> <disk.st> <frames> [script]
 * script lines: "<frame> key <scancode> <0|1>" or "<frame> joy <port> <bits>" or "<frame> shot"
 * Writes shot_<frame>.ppm. */
void st_get_palette(unsigned short *p);
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "st.h"

static void shot(long f) {
    char name[64]; snprintf(name, sizeof name, "shot_%05ld.ppm", f);
    FILE *o = fopen(name, "wb"); if (!o) return;
    int W = ST_W, H = ST_H;
    const uint32_t *fb = getenv("BIGVIEW") ? st_display_framebuffer2(&W, &H) : getenv("OWNVIEW") ? st_display_framebuffer() : st_framebuffer();
    fprintf(o, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) { uint8_t p[3] = { fb[i] >> 16, fb[i] >> 8, fb[i] }; fwrite(p, 1, 3, o); }
    fclose(o);
}

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "usage\n"); return 1; }
    if (getenv("STLOG")) st_set_log(atoi(getenv("STLOG")));
    if (st_init(argv[1], argv[2], argv[3])) return 1;
    if (getenv("OWNVIEW")) st_set_own_view(atoi(getenv("OWNVIEW")));
    if (getenv("FOURP")) st_set_four_players(atoi(getenv("FOURP")));
    if (getenv("BIGVIEW")) { int fo = 1, c = 20, r = 12; sscanf(getenv("BIGVIEW"), "%d,%d,%d", &fo, &c, &r); st_set_view(fo, c, r); }
    long frames = atol(argv[4]);
    long ev_f[4096]; char ev_t[4096][8]; int ev_a[4096], ev_b[4096]; int nev = 0, ei = 0;
    if (argc > 5) {
        FILE *s = fopen(argv[5], "r"); char line[128];
        while (s && fgets(line, sizeof line, s) && nev < 4096) {
            ev_a[nev] = ev_b[nev] = 0;
            if (sscanf(line, "%ld %7s %i %i", &ev_f[nev], ev_t[nev], &ev_a[nev], &ev_b[nev]) >= 2) nev++;
        }
        if (s) fclose(s);
    }
    int every = getenv("SHOTEVERY") ? atoi(getenv("SHOTEVERY")) : 0;
    long save_at = getenv("SAVEAT") ? atol(getenv("SAVEAT")) : -1;
    long check_at = getenv("CHECKAT") ? atol(getenv("CHECKAT")) : -1;
    const char *statefile = getenv("STATEFILE");
    static uint8_t *snap; size_t snaplen = 0; int replayed = 0;
    uint32_t crc_first = 0;
    long f0 = 0;
    if (getenv("LOADFILE")) {      /* start from a saved state file */
        FILE *sf = fopen(getenv("LOADFILE"), "rb"); snap = malloc(st_state_max());
        size_t n = fread(&f0, 1, sizeof f0, sf); n = fread(snap, 1, st_state_max(), sf); fclose(sf);
        if (st_load_state(snap, n)) { fprintf(stderr, "load failed\n"); return 1; }
        while (ei < nev && ev_f[ei] < f0) ei++;
        fprintf(stderr, "loaded state at frame %ld (%zu bytes)\n", f0, n);
    }
    for (long f = f0; f < frames && !st_quit_requested(); f++) {
        if (f == save_at && !replayed) {
            if (!snap) snap = malloc(st_state_max());
            snaplen = st_save_state(snap, st_state_max());
            fprintf(stderr, "saved state at frame %ld (%zu bytes)\n", f, snaplen);
            if (statefile) { FILE *sf = fopen(statefile, "wb"); fwrite(&f, 1, sizeof f, sf); fwrite(snap, 1, snaplen, sf); fclose(sf); }
        }
        while (ei < nev && ev_f[ei] == f) {
            if (!strcmp(ev_t[ei], "key")) st_key(ev_a[ei], ev_b[ei]);
            else if (!strcmp(ev_t[ei], "joy")) { if (ev_a[ei] >= 2) st_joy_ext(ev_a[ei], ev_b[ei]); else st_joy(ev_a[ei], ev_b[ei]); }
            ei++;
        }
        st_run_frame();
        { static char *dl; static int init; if (!init) { dl = getenv("RAMDUMP"); init = 1; }
          if (dl) { char key[16]; snprintf(key, sizeof key, ",%ld,", f); char buf[4096]; snprintf(buf, sizeof buf, ",%s,", dl);
            if (strstr(buf, key)) { extern void st_dump_ram(const char *); char nm[64]; snprintf(nm, sizeof nm, "ram_%ld.bin", f); st_dump_ram(nm); } } }
        { static int16_t ab[882]; st_audio(ab, 882, 44100);
          static FILE *wf; if (!wf && getenv("WAV")) { wf = fopen(getenv("WAV"), "wb"); }
          if (wf) fwrite(ab, 2, 882, wf); }
        int want = every && (f % every == 0);
        for (int i = 0; i < nev; i++) if (ev_f[i] == f && !strcmp(ev_t[i], "shot")) want = 1;
        if (want) shot(f);
        if (f == check_at) {
            uint32_t c = st_state_crc();
            fprintf(stderr, "crc at frame %ld = %08x%s\n", f, c, replayed ? " (after restore+replay)" : "");
            char nm[64]; snprintf(nm, sizeof nm, "chk_%d.ppm", replayed); rename("shot_tmp.ppm", nm);
            if (save_at >= 0 && !replayed && snaplen) {
                crc_first = c; replayed = 1;
                if (st_load_state(snap, snaplen)) { fprintf(stderr, "restore failed\n"); return 1; }
                f = save_at - 1; ei = 0; while (ei < nev && ev_f[ei] < save_at) ei++;
                continue;
            }
            if (replayed) fprintf(stderr, "%s\n", c == crc_first ? "MATCH" : "MISMATCH");
        }
    }
    shot(frames);
    if (getenv("PALDUMP")) { unsigned short p[16]; st_get_palette(p); for (int i=0;i<16;i++) fprintf(stderr,"%x:%03x ", i, p[i]); fprintf(stderr,"\n"); }
    fprintf(stderr, "final crc %08x\n", st_state_crc());
    { extern void st_dump_wpages(void); if (getenv("WTRACK")) st_dump_wpages(); }
    { extern void st_dump_wpc(void); if (getenv("WPCLO")) st_dump_wpc(); }
    return 0;
}
