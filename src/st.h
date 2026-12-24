#ifndef ST_PORT_H
#define ST_PORT_H
#include <stdint.h>
#include <stddef.h>

#define ST_W 320
#define ST_H 200

/* joystick bits (IKBD format) */
#define JOY_UP    0x01
#define JOY_DOWN  0x02
#define JOY_LEFT  0x04
#define JOY_RIGHT 0x08
#define JOY_FIRE  0x80

int  st_init(const char *prg_path, const char *data_dir, const char *disk_image);
void st_run_frame(void);           /* run one 50 Hz frame */
const uint32_t *st_framebuffer(void); /* ST_W*ST_H ARGB, valid after a frame */
int  st_quit_requested(void);
void st_key(int scancode, int down);  /* ST scancode make/break */
void st_joy(int port, uint8_t bits);  /* port 0 or 1 */
void st_audio(int16_t *out, int samples, int rate); /* mono PSG output */
void st_set_log(int level);
/* copy the disk's root files into dir; names gets "A.PRG,B.HS," */
int  st_extract_files(const char *img, const char *dir, char *names, size_t nlen);

/* make the game's file <atari_name> (e.g. "TIMELORD.HS") use host <path> instead */
void st_set_file_alias(const char *atari_name, const char *path);
uint32_t st_state_crc(void);
/* machine snapshots: buffers must hold st_state_max() bytes */
size_t   st_state_max(void);
size_t   st_save_state(uint8_t *buf, size_t cap);   /* returns size, 0 on error */
int      st_load_state(const uint8_t *buf, size_t len);
void     st_audio_discard(void);
uint32_t st_ram_crc(const uint8_t *state);
/* own view in two-player games (release v2.0): 0 = normal split screen,
 * 1 = full view following Bandit 1, 2 = following Bandit 2 */
void st_set_own_view(int mode);
void st_own_view_suspend(int on);     /* during rollback replays */
int  st_own_view_supported(void);
const uint32_t *st_display_framebuffer(void);
/* follow = 0 off, 1..4 = Bandit k (1 also covers the 1-player game),
 * 9 = only in 1-player games; view size in 16x16 tiles.
 * 10 = split screen for 3-4 players on one PC: 11x11 views, 26x11 (cols > 11), or for
 * 3 players three taller views side by side (rows > 11) */
void st_set_view(int follow, int cols, int rows);
/* the picture to show: either the 320x200 screen or a larger own view */
const uint32_t *st_display_framebuffer2(int *w, int *h);
/* 4-player mode (release v2.0): bandits 3 and 4 join a 2-player game */
void st_set_four_players(int on);
int  st_four_players_active(void);
int  st_bandits_in_play(void);
int  st_controller(int bandit);
void st_game_info(int *level, int *players, long *score);
void st_joy_ext(int port, uint8_t bits);   /* port 2 = Bandit 3, 3 = Bandit 4 */
uint32_t st_game_build(void);   /* identifies the game logic; network players must match */
#endif
