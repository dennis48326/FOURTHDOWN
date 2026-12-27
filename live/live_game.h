/* Which game this is. Each port has one of these, in its own module (NFL 2K5: src/live.inc); the rest in this folder is the
 * same for every game. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t title;             /* the Xbox title id: the server tells the games apart by it (server/games) */
    const char *name;           /* as a player reads it */
    const char *env;            /* "NFL": in front of the names of settings, NFL_LIVE and so on */
    const char *key_file;       /* the player's key, next to the program. Who has it is this player. */
    int discord_only;           /* 1: no names typed by players: without a Discord account nobody signs in */
} LiveGame;
extern const LiveGame live_game;

const char *live_env(const char *what);         /* the setting <env>_<what>, NULL = not set. The comments here call them NFL_... */

#ifdef __cplusplus
}
#endif
