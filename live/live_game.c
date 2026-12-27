/* See live_game.h. */
#include <stdio.h>
#include <stdlib.h>
#include "live_game.h"

const char *live_env(const char *what)
{
    char name[64];
    snprintf(name, sizeof name, "%s_%s", live_game.env, what);
    return getenv(name);
}
