#ifndef TB_LAUNCHER_H
#define TB_LAUNCHER_H

typedef struct {
    char img[1100];       /* disk image path */
    int  mode;            /* 0 = this PC, 1 = host, 2 = join */
    char host[256];
    int  port;
    int  own_view;        /* 0 split, 1 own, 2-4 bigger */
    int  players;         /* host: 2-4 */
    int  split_layout;    /* 3-4 players on one PC: 0 = classic split, 1 = wide views, status underneath,
                           * 2 = side by side, status underneath (3 players only) */
    int  delay;
    int  rollback;
    int  fullscreen;
    int  online;          /* network game through the relay, with a room code */
    char room[16];        /* join: the room code */
    char relay[512];      /* relay address (RelayURL in TimeBandit.ini overrides the built-in one) */
} launch_opts_t;

/* Shows the launcher window (Windows only). dir = folder of the exe.
 * opts is pre-filled with defaults / anything given on the command line.
 * Returns 1 to start the game, 0 to quit. */
int run_launcher(const char *dir, launch_opts_t *opts);

#endif
