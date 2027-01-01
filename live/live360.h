/* The game's side for ports of Xbox 360 games. The first Xbox's games had Xbox Live's library in them (live_xbox.inc answers it); the
 * 360 had it in the console, so a port gives its stand-in for the console what is here: who the player is, his friends, and
 * connections to the servers of the game's maker (EA's), which our server answers (server/blaze.hpp).
 *
 * Such a connection is a TCP one to this PC: l3_port says to which port, and from there it goes through the sign-in's own
 * connection. Nothing here knows a game or a recompiler. Every function may be called from any thread. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint64_t xuid; char name[16]; uint32_t state; uint64_t session; } L3Friend;
                                                /* state: LV_IS_ONLINE ... (live_proto.h), as on the console. session: what he invites to */

/* Signs in as live_game with this PC's key, and again when the connection is lost. changed: called when the sign-in (0) or a friend (1)
 * changes, in the thread of this. server: "address[:port]", LV_PORT_360 if there is none in it. */
int l3_start(const char *server, void (*changed)(int friends_only));
void l3_stop(void);                             /* signs out */
void l3_server(const char *server, char *full, int room);       /* with the port, for live_discord.h too */
int l3_wait(int ms);                            /* until it is decided. 1 = signed in */
int l3_on(void);
int l3_why(char *text, int room);               /* while he is not signed in: LV_ELSEWHERE ... (live_proto.h), and in words */
uint64_t l3_xuid(void);
void l3_name(char *name, int room);
int l3_friends(L3Friend *to, int room);         /* how many */
void l3_invite(int what, uint64_t xuid, uint64_t session);      /* LV_I_SEND ...: a friend, to a session of the console */
uint16_t l3_port(const char *host, uint16_t port);      /* a TCP port of this PC that stands for this one. 0 = no,
                                                           as while he is not signed in: the game must find nobody there */
/* The others in a match. The game's UDP sockets are real ones of this PC; every port of another player is one here too (127.0.0.1), and what is
 * sent there goes to him through the server, which only lets it through within a match. */
uint16_t l3_peer_port(uint64_t xuid, uint16_t port);    /* which one stands for that port of his. 0 = none left */
int l3_peer_at(uint16_t here, uint64_t *xuid, uint16_t *port);  /* the other way round */
void l3_bound(uint16_t port, uint16_t here);            /* a UDP socket of the game: the port it asked for, and the one it has */

#ifdef __cplusplus
}
#endif
