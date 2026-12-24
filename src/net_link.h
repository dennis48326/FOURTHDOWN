/* The connection between two copies of the game (README "Two copies"): one UDP port, an agreement before the match, then
 * the game's own packets, a checksum of the match, and goodbye. No game code in here. */
#pragma once
#include <stdint.h>

#define NL_AGREEMENT 416u               /* the game's own (0x2A1110), sent by the host */
#define NL_CHECKS 6u                    /* checksums a tick */
#define NL_BATCH 8u                     /* ticks in a packet of them */

typedef struct { uint32_t protocol, game; uint16_t name[16]; } NlPlayer;
typedef struct { uint32_t tick; uint16_t v[NL_BATCH][NL_CHECKS]; } NlChecks;

int nl_open(int port, const char *peer, const NlPlayer *me);    /* peer "address:port" = join, NULL = host */
void nl_close(void);                                            /* says goodbye */
int nl_is_host(void);
void nl_pump(void);                                             /* takes what has come, sends what is due */
const NlPlayer *nl_peer(void);                                  /* the other player, once known */
void nl_offer(const void *agreement);                           /* host: once it is ready to start */
int nl_agreed(void *agreement);                                 /* both have it */
int nl_gone(void);                                              /* the other side said goodbye */
int nl_send(const void *data, int bytes);                       /* the game's packets */
int nl_recv(void *data, int room);
void nl_send_checks(const NlChecks *c);
int nl_recv_checks(NlChecks *c);
void nl_stats(char *text, int room);
