/* The start-up launcher (launcher.cpp): opens in the game window before
 * anything loads, picks the game files and the PC options, and keeps them in
 * nfl2k5.ini next to the executable. Escape in the game comes back to it
 * (main.c nfl_escape_to_launcher: the process starts itself again with
 * --launcher; the recompiled runtime sits at fixed addresses and cannot be
 * set up twice in one process). */
#ifndef NFL_LAUNCHER_H
#define NFL_LAUNCHER_H

#define NFL_SERVER "majesticjupiter.com"       /* the FOURTHDOWN server */

#ifdef __cplusplus
extern "C" {
#endif

enum { NFL_ASPECT_4_3, NFL_ASPECT_16_9, NFL_ASPECT_STRETCH };

typedef struct {
    char game_dir[1024];   /* game=       "" = the "game" folder next to the exe */
    int  fullscreen;       /* fullscreen= the display's own size, borderless */
    int  window_w, window_h; /* window=  WxH, windowed mode */
    int  aspect;           /* aspect=     4:3 | 16:9 (the game's widescreen mode) | stretch */
    int  msaa;             /* msaa=       1 (off), 2, 4, 8 */
    int  aniso;            /* aniso=      1 (the game's own), 2, 4, 8, 16 */
    int  scale;            /* resolution= auto (0) or 1..8 x the game's 640x480 / 720x480 */
    int  ticker;           /* ticker=     1 = the real NFL's scores under the picture (ticker.cpp) */
    int  icons;            /* button_icons= auto | xbox | switch | ps5 | ps4 | ps3: the button pictures (pad_icons.h) */
    int  audio;            /* audio=      0 = muted */
    int  show_launcher;    /* launcher=   open the launcher when started by hand */
    char playbooks[2048];  /* playbook=   the books in use, <exe dir>\playbooks\<name>.pb (play_designer.inc), '|' between
                            *             them, one per team at most; "" = the game's own */
    char online_name[16];  /* online_name=   what the other player sees */
    int  online_port;      /* online_port=   UDP, hosting */
    int  online_quarter;   /* online_quarter= minutes, hosting */
    char online_server[128]; /* in place of Xbox Live: NFL_SERVER, unless there is a server_override=address[:port] */
    char online_recent[512]; /* online_recent= addresses joined before, '|' between them */
    int  playbook_all;     /* playbook_teams= own (0: only the teams they were made from) | all: the first one for the rest */
} NflSettings;

void nfl_settings_load(NflSettings *s);
void nfl_settings_save(const NflSettings *s);
/* The game folder in effect (game_dir, or <exe dir>\game), no trailing slash. */
void nfl_settings_game_dir(const NflSettings *s, char *out, int size);
/* The file of the n-th playbook in use, "" = no more. */
void nfl_settings_playbook(const NflSettings *s, int n, char *out, int size);

/* The play designer in a window of its own (--play-designer=<the game's process id>), opened from the game's menu
 * (create_plays.inc). The game says which team and side in shared memory; `request` counts up each time it asks.
 * The window closes with the game. --play-designer=<team>[:def] opens it without a game (testing). The
 * NFL_LAUNCHER_* test variables below work here too (NFL_LAUNCHER_TEST=<seconds>: closes by itself). */
#define NFL_DESIGNER_LINK "Local\\nfl2k5_play_designer_%lu"
#define NFL_LIVE_KEPT 64
enum { NFL_TEST_STARTED, NFL_TEST_MATCH, NFL_TEST_MENU }; /* the game's answer; not out of a match / not from this menu */
/* One frame of a play (play_test.inc pt_watch): feet from the ball's spot, x + = the offense's left, y + = towards the
 * defense. */
typedef struct {
    int state;             /* 0 nothing to see, 12 going to the line, 13 set, 14 the ball is in play, 15-18 over */
    int snap;              /* counts the plays */
    float clock;           /* the play clock */
    float spot_x;          /* the ball's spot from the middle of the field */
    float ball[3];         /* x, y, height */
    int on[2];             /* bit = this player (0-10 as in the playbook) is there: offense, defense */
    float at[2][11][2];
} NflLive;
typedef struct {
    volatile long request;
    char team[8];          /* "SF" */
    int side;              /* 0 offense, 1 defense */
    /* TEST (the designer writes, then counts `test` up; the game does it, writes `answer`, then answered = test) */
    volatile long test, answered;
    int answer;
    char own[8], opp[8];
    int test_side;         /* own's: 0 offense, 1 defense */
    int play, front, cover; /* the plays' numbers in the two teams' files */
    int formation[2];      /* and the formations: offense, defense */
    /* every frame of the game; the newest is live[(frames - 1) % NFL_LIVE_KEPT] */
    volatile long frames;
    NflLive live[NFL_LIVE_KEPT];
} NflDesignerLink;
int nfl_designer_run(const char *arg);
/* "49ers" for "SF"; NULL when it is not a team with a playbook. */
const char *nfl_designer_team(const char *code);

/* Runs the launcher in the game window (gfx_open done) until KICKOFF (1;
 * settings saved) or QUIT / the window closing (0).
 * NFL_LAUNCHER_TEST=<seconds>[:<page 0-5>] (testing): that page, KICKOFF by
 * itself after that time; NFL_LAUNCHER_SHOT=<file.bmp>: its last frame.
 * NFL_LAUNCHER_MOUSE="<ms>:<move|down|up>:<x>:<y>,...", "<ms>:type:<text>"
 * and "<ms>:shot:<file.bmp>": a scripted mouse (client pixels).
 * NFL_LAUNCHER_IMAGE=<iso>: as if dropped on the window. */
int nfl_launcher_run(NflSettings *s);

#ifdef __cplusplus
}
#endif

#endif
