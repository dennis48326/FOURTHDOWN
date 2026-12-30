/* The connection to the server that takes Xbox Live's place (server/README.md): signs in, keeps the connection, brings
 * messages in both directions (live_proto.h). No game code in here; a thread of its own. Every function may be called
 * from any thread. */
#pragma once
#include <stdint.h>
#include "live_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { LL_OFF, LL_CALLING, LL_ON, LL_FAILED } LlState;

/* server "address[:port]"; title: which game (its Xbox title id); name: 15 letters at most; play: what two games need to have in common, asked for in the
 * thread, since it reads files. The player's secret is in a file next to the program, made here when there is none. */
int ll_open(const char *server, uint32_t title, const char *name, void (*play)(uint32_t play[3]));
void ll_close(void);                                    /* signs out */
LlState ll_state(void);
int ll_secret(uint8_t secret[32]);                       /* the player's, from the file; made when there is none. 0 = no */
struct sockaddr_in;
int ll_find(const char *server, struct sockaddr_in *at); /* "address[:port]" */
void ll_name(char *name, int room);                     /* what the server calls us (with Discord: the name there) */
void ll_explain_why(int why, char *text, int room);
int ll_why(void);                                       /* LL_FAILED: LV_NO_ANSWER ... */
void ll_explain(char *text, int room);                  /* the same in words */
uint32_t ll_id(void);                                   /* ours for this sign-in, */
uint64_t ll_xuid(void);                                 /* and for good */
int ll_ping(void);                                      /* ms, -1 = not known yet */
void ll_server(char *name, int room);                   /* what it calls itself */
int ll_place(LvPlace *at);                              /* its address */
int ll_send(int kind, const void *body, int bytes);
int ll_send_loose(int kind, const void *body, int bytes);        /* without a number: LV_PEER */
int ll_recv(int *kind, void *body, int room);           /* bytes, -1 = nothing */

#ifdef __cplusplus
}
#endif
