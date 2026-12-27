/* The Discord sign-in on the launcher's ONLINE page: which kind of server it is, whether this PC is linked to an account
 * there, and linking it through the browser. The game itself then signs in with the PC's key alone (live_link.h). */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LD_IDLE,
    LD_ASKING,          /* the server, what it is and who we are */
    LD_BROWSER,         /* waiting for the player and his browser */
    LD_LINKING,         /* the server asks Discord */
    LD_NAMES,           /* a server without Discord: names and keys */
    LD_UNLINKED,        /* with Discord; this PC is not linked yet. ld_why: the last try */
    LD_LINKED,          /* ld_name */
    LD_FAILED           /* ld_why */
} LdState;
enum { LD_W_CANCELLED = 100, LD_W_DECLINED, LD_W_PORT, LD_W_TIME, LD_W_BROWSER };      /* besides LV_... */

void ld_ask(const char *server);        /* these three begin something; a second one ends the first */
void ld_link(const char *server);
void ld_unlink(const char *server);
void ld_stop(void);
LdState ld_state(void);
void ld_name(char *name, int room);
void ld_explain(char *text, int room);  /* why not; empty = nothing to say */
void ld_open_browser(void);             /* the page once more */

#ifdef __cplusplus
}
#endif
