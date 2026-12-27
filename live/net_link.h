/* The connection between two copies of the game (README "Two copies"): one UDP port, a comparison of the two games, an
 * agreement before the match, then the game's own packets, a checksum of the match, and goodbye. No game code in here.
 * The launcher opens it and it stays open while the game loads: a thread of its own keeps it alive. Every function may
 * be called from any thread. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef NL_AGREEMENT                    /* (another game: another size, for the whole program) */
#define NL_AGREEMENT 416u               /* the game's own (NFL 2K5: 0x2A1110), sent by the host */
#endif
#define NL_CHECKS 6u                    /* checksums a tick */
#define NL_BATCH 8u                     /* ticks in a packet of them */
#define NL_PORT 32000                   /* unless another is chosen */

/* protocol stays first and four bytes long: it is how two versions tell each other apart. */
typedef struct { uint32_t protocol, game, data; uint16_t name[16]; } NlPlayer;
typedef struct { uint32_t tick; uint16_t v[NL_BATCH][NL_CHECKS]; } NlChecks;

typedef enum {
    NL_CLOSED,
    NL_WAITING,         /* host: nobody yet */
    NL_CALLING,         /* guest: no answer yet */
    NL_CONNECTED,       /* the two games fit together */
    NL_AGREED,          /* both have the agreement: the match */
    NL_GONE             /* over: nl_reason says why. A host goes back to waiting instead until there is an agreement. */
} NlState;
typedef enum {
    NL_NONE, NL_LEFT, NL_SILENT,                                /* said goodbye; nothing heard any more */
    NL_NO_ANSWER, NL_VERSION, NL_GAME, NL_DATA, NL_BUSY,        /* why a guest could not join */
    NL_NO_PORT, NL_NO_ADDRESS                                   /* nl_open failed */
} NlReason;

int nl_open(int port, const char *peer, const NlPlayer *me);    /* peer "address[:port]" = join, NULL = host */
/* A match the server brought about (live_link.h): both have its key. The two look for each other with the server's help and
 * play through it when there is no direct way. There is nothing to agree on any more: connected is NL_AGREED at once. */
int nl_open_met(uint32_t server_ip, uint16_t server_port, const uint8_t key[16], int host, const NlPlayer *me);
int nl_relayed(void);                                           /* it goes through the server */
void nl_close(void);                                            /* says goodbye */
NlState nl_state(void);
/* The last thing that went wrong; name (16) gets whom it was about, "" when not known. For a host: about the last guest. */
NlReason nl_reason(char *name);
int nl_is_host(void);
int nl_port(void);
int nl_ping(void);                                              /* ms, -1 = not known yet */
void nl_ready(int on);                                          /* this side can start the match now */
int nl_peer_ready(void);
void nl_me(NlPlayer *p);
int nl_peer(NlPlayer *p);                                       /* the other player, once known */
void nl_offer(const void *agreement);                           /* host: once both are ready */
int nl_agreed(void *agreement);                                 /* both have it */
int nl_gone(void);                                              /* the other side said goodbye */
int nl_send(const void *data, int bytes);                       /* the game's packets */
int nl_recv(void *data, int room);
void nl_send_checks(const NlChecks *c);
int nl_recv_checks(NlChecks *c);
/* What went wrong, or is going on, in words for the player. */
void nl_explain(char *text, int room);
void nl_stats(char *text, int room);
/* This PC's addresses on its networks, "192.168.1.20" and so on, one a line. */
void nl_own_addresses(char *text, int room);

#ifdef __cplusplus
}
#endif
