/* What the game and the server say to each other (server/fourthdown_server.cpp, live_link.c). UDP, one message a packet.
 * Plain C without anything of the game or of Windows: both programs are built from it. All numbers little-endian.
 *
 * Which game:  the server is for several. LOGIN has the game's number (the title id of the Xbox) in its head, as id; 0 = NFL 2K5,
 *              which did not send one at first. Records, matches and news are apart for each; names and friends are not.
 * Signing in:  HELLO -> COOKIE -> LOGIN -> WELCOME (or REFUSED). The player's secret never leaves the PC. The server
 * gets a number made from it and the server's own (the verifier) once, when the name is new, and afterwards only proofs
 * that the player still has it. From then on every packet carries a number that only the two of them can make (mac).
 * With Discord:  the server knows a player by his key alone (who); LV_LINK ties a key to somebody's Discord account. The
 *              launcher gets a one-time code from Discord through the browser, the server changes it for the player's
 *              number and name (server/discord.cpp). The code is worthless without the app's secret, which only the
 *              server has, and it is bound (PKCE, lv_code_verifier) to this key, this server and the address typed in.
 * After that:  messages with a number each (seq), sent again until the other side has them, in order (LvPipe).
 * A match:     both ask for its key (LV_MATCH); their match sockets show it to the server (LvMeet), which tells each
 *              where the other is (LvMet). They try to reach each other directly; if that does not work, the server
 *              passes the match's packets on (net_link.c). */
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LV_VERSION 2u                   /* one more when the two programs no longer understand each other */
#define LV_PORT 32100
#define LV_PORT_360 32360               /* the same server's port for Xbox 360 games: everything else is the same on both */
#define LV_DISCORD_PORT 32101           /* TCP on the player's own PC only, while he signs in: Discord sends his browser there */
#define LV_DISCORD_BACK "http://127.0.0.1:32101/discord"        /* registered with Discord, letter by letter */
#define LV_MAGIC 0x3156444Cu            /* "LDV1" */
#define LV_MEET_MAGIC 0x4D56444Cu       /* "LDVM" */
#define LV_BODY 1152
#define LV_WINDOW 64
#define LV_NEWS_ROOM 2400               /* letters: what the game's page has room for */
#define LV_NEWS_PART 1100
#define LV_MAC 8
#define LV_ROWS 25                      /* a page of a leaderboard */
#define LV_ROW_VALUES 32
#define LV_STAT_RATING 0xFFFE           /* what a leaderboard is sorted by, and the place in it: numbers of Xbox Live's own */
#define LV_STAT_RANK 0xFFFF

enum {
    /* before the sign-in (no mac, except WELCOME), and those without a number */
    LV_HELLO = 1, LV_COOKIE, LV_LOGIN, LV_REFUSED, LV_WELCOME, LV_ACK, LV_BYE, LV_LINK, LV_LINKED,
    /* game -> server */
    LV_SESSION = 32,                    /* LvSessionPut: open or change ours */
    LV_SESSION_END,                     /* u64 id */
    LV_SEARCH,                          /* LvSearch */
    LV_PRESENCE,                        /* LvPresence */
    LV_FRIEND,                          /* LvFriendDo */
    LV_INVITE,                          /* LvInviteDo */
    LV_TELL,                            /* u32 to; then what: passed on as it is */
    LV_MATCH,                           /* u32 with whom */
    LV_STATS_PUT,                       /* LvStat ... */
    LV_STATS_GET,                       /* u32 req, u64 whose; then LvStat ... (type and value unused) */
    LV_BOARD_GET,                       /* LvBoardGet, then u16 which values ... */
    LV_RATE,                            /* LvRate: how a ranked match went, for the rating */
    LV_WIRE,                            /* LvWire, then data: a connection of the game to its maker's own server (EA's), as if there were one */
    LV_PEER,                            /* LvPeer (whom), then data: a packet for somebody in the same match. Without a number: it may get lost, as over the internet */
    /* server -> game */
    LV_SESSION_IS = 64,                 /* LvSessionIs */
    LV_FOUND,                           /* LvFound, then its attributes */
    LV_FOUND_END,                       /* u32 req */
    LV_FRIEND_IS,                       /* LvFriendIs */
    LV_TOLD,                            /* u32 from; then what */
    LV_MATCH_KEY,                       /* LvMatchKey */
    LV_STATS_ARE,                       /* u32 req; then LvStat ... */
    LV_KICK,                            /* u8 why (below) */
    LV_NEWS,                            /* u8 part (0 ...), u8 parts; then some of the text, a byte a letter, lines end with \n */
    LV_BOARD_IS,                        /* LvBoardIs, then its rows: LvBoardRow, then LvBoardValue for each asked for */
    LV_WIRED,                           /* LvWire, then data: the other way */
    LV_PEERED                           /* LvPeer (from whom), then data */
};

/* why not */
enum { LV_OK, LV_NO_ANSWER, LV_NO_ADDRESS, LV_OTHER_VERSION, LV_NAME_TAKEN, LV_BAD_NAME, LV_NO_ACCOUNT, LV_CLOSED, LV_FULL, LV_BANNED,
       LV_ELSEWHERE, LV_LOST, LV_LATER,
       LV_NEEDS_DISCORD, LV_WAIT, LV_NO_DISCORD, LV_WRONG_ADDRESS, LV_OTHER_GAME };

/* a friend's state, the game's own bits */
enum { LV_IS_ONLINE = 1, LV_IS_PLAYING = 2, LV_IS_VOICE = 8, LV_IS_JOINABLE = 0x10,
       LV_SENT_INVITE = 0x04000000, LV_GOT_INVITE = 0x08000000, LV_INVITE_YES = 0x10000000, LV_INVITE_NO = 0x20000000,
       LV_SENT_REQUEST = 0x40000000 };
#define LV_GOT_REQUEST 0x80000000u
enum { LV_F_ASK, LV_F_DROP, LV_F_YES, LV_F_NO, LV_F_BLOCK };
enum { LV_I_SEND, LV_I_REVOKE, LV_I_YES, LV_I_NO };

#pragma pack(push, 1)
typedef struct { uint32_t magic, id, count, seq, ack; uint8_t kind; } LvHead;          /* then the body, then the mac (id: who; in LOGIN: which game) */
typedef struct { uint32_t version; uint8_t nonce[16]; uint8_t pad[44]; } LvHello;       /* (not shorter than its answer) */
typedef struct { uint8_t cookie[16], server[16]; uint64_t discord; } LvCookie;           /* discord: the app's number, 0 = names and keys only */
typedef struct {
    uint32_t version;
    uint8_t nonce[16], cookie[16];
    char name[16];
    uint32_t play[3];                   /* what two games need to have in common: this port's version, the game, its data */
    uint8_t proof[32];
    uint8_t is_new, verifier[32];       /* only when the server has said LV_NO_ACCOUNT */
    uint8_t who[16];                    /* which key it is (lv_who) */
} LvLogin;
enum { LV_L_ASK, LV_L_LINK, LV_L_UNLINK };
typedef struct {
    uint32_t version;
    uint8_t nonce[16], cookie[16], what;
    uint8_t who[16], proof[32];
    uint8_t verifier[32], seed[32];     /* only with LV_L_LINK, as the rest */
    char host[64], code[160];
} LvLink;
typedef struct { uint8_t nonce[16], why; char name[16]; } LvLinked;
typedef struct { uint8_t nonce[16], why; } LvRefused;
typedef struct { uint8_t nonce[16]; uint32_t id; uint64_t xuid; uint16_t players; char server[24], name[16]; } LvWelcome;

typedef struct { uint64_t id; uint8_t open[4]; uint8_t attrs; } LvSessionPut;          /* open: public filled, public open, private
                                                                                         * filled, private open; then its attributes: */
typedef struct { uint32_t id; uint16_t bytes; } LvAttr;                                 /* id with the type in it, then the value */
typedef struct { uint64_t id; uint8_t key[16]; } LvSessionIs;
typedef struct { uint32_t req; uint64_t session; uint8_t most, filters; } LvSearch;     /* session 0 = any; then: */
typedef struct { uint32_t id; int64_t value; } LvFilter;
typedef struct { uint32_t req; uint64_t id; uint32_t host; uint8_t key[16], open[4]; uint16_t ping; uint8_t attrs; } LvFound;
typedef struct { uint32_t state; uint64_t session; uint8_t bytes, data[32]; } LvPresence;
typedef struct { uint8_t what; uint64_t xuid; } LvFriendDo;
typedef struct { uint8_t what; uint64_t xuid, session; } LvInviteDo;                    /* (revoke: xuid 0 = everybody) */
/* data: what his game says of the match, bytes of it. Without any, he may be in another game: its number (u32) and its name, or 0. */
typedef struct { uint64_t xuid; char name[16]; uint8_t gone; uint32_t state; uint64_t session; uint8_t bytes, data[32]; } LvFriendIs;
typedef struct { uint32_t with; uint8_t key[16]; } LvMatchKey;
typedef struct { uint32_t board; uint16_t id; uint8_t type; uint64_t value; } LvStat;
typedef struct { uint32_t req, board, from; uint8_t rows, values; } LvBoardGet;         /* from: 1 = the best */
typedef struct { uint32_t req, all; uint8_t rows, first, count; } LvBoardIs;             /* all: players in it; rows: of this page; first, count: in here */
typedef struct { uint64_t xuid; char name[16]; } LvBoardRow;
typedef struct { uint8_t type; uint64_t value; } LvBoardValue;                           /* type 0 = none */
typedef struct { uint64_t with; double won, weight; } LvRate;                           /* won: 1 or 0; weight: 0 to 1 */

typedef struct { uint32_t ip; uint16_t port; } LvPlace;                                 /* as in a sockaddr_in */
typedef struct { uint32_t magic; uint8_t key[16], side, places; LvPlace own[3]; } LvMeet;  /* its addresses on its own network */
typedef struct { uint32_t magic; uint8_t key[16], side, places; LvPlace at[4]; } LvMet;    /* where the other one is; places 0 = not here yet */
enum { LV_W_DATA, LV_W_OPEN, LV_W_CLOSE };
#define LV_WIRES 8                      /* at most so many at once */
typedef struct { uint8_t wire, what; } LvWire;           /* wire: the game's number for it. OPEN: then the name it asked for and ":port"; no answer */
#define LV_WIRE_PART (LV_BODY - 2)
typedef struct { uint64_t xuid; uint16_t from, to; } LvPeer;                             /* from, to: the games' own port numbers */
#define LV_PEER_ROOM 1400               /* with the LvPeer: more than LV_BODY, since games fill their packets up to what the Xbox let through */
#pragma pack(pop)

/* ---- numbers nobody else can make (SHA-256, HMAC) ---- */
void lv_sha256(const void *data, size_t bytes, uint8_t out[32]);
void lv_hmac(const uint8_t *key, size_t key_bytes, const void *data, size_t bytes, uint8_t out[32]);
int lv_same(const void *a, const void *b, size_t bytes);                                /* takes as long whatever they are */
void lv_verifier(const uint8_t secret[32], const uint8_t server[16], uint8_t out[32]);
/* proof: that we have the verifier; otherwise the key of the packets. */
void lv_prove(const uint8_t verifier[32], const uint8_t nonce[16], const uint8_t cookie[16], int proof, uint8_t out[32]);

/* A number for a key that gives nothing away about it. */
void lv_who(const uint8_t verifier[32], uint8_t out[16]);
/* The secret that Discord's code is made for (64 letters and a 0). */
void lv_code_verifier(const uint8_t seed[32], const uint8_t verifier[32], const uint8_t server[16], const char host[64], char out[65]);

/* ---- messages that arrive ---- */
typedef struct { uint64_t sent_at; uint16_t bytes; uint8_t kind, times, body[LV_BODY]; } LvItem;
typedef struct {
    uint32_t id;
    uint8_t key[32];
    uint8_t server;                     /* which end this is */
    uint32_t count, seen;               /* packets sent, the newest one received */
    uint32_t first, next;               /* waiting to be confirmed: first .. next - 1 */
    uint32_t got;                       /* the last message received */
    int owe;                            /* a confirmation */
    uint64_t heard, said;               /* ms */
    int ping;                           /* ms, -1 = not known */
    LvItem q[LV_WINDOW];
} LvPipe;
typedef void (*LvOut)(void *to, const void *data, int bytes);

void lv_pipe_open(LvPipe *p, uint32_t id, const uint8_t key[32], int server, uint64_t now);
/* A packet for this pipe: 0 = not genuine; 1 = nothing new in it; 2 = a message: kind, and body within the packet;
 * 3 = goodbye; 4 = one without a number (LV_PEER, LV_PEERED). fresh: newer than all before, so its sender's address is where to answer. */
int lv_pipe_take(LvPipe *p, const uint8_t *packet, int bytes, uint64_t now, int *kind, const uint8_t **body, int *body_bytes, int *fresh);
int lv_pipe_put(LvPipe *p, int kind, const void *body, int bytes);                      /* 0 = no room: the other side is gone */
/* Sends what is new or was not confirmed in time, and a sign of life every `alive` ms. */
void lv_pipe_run(LvPipe *p, uint64_t now, int alive, LvOut out, void *to);
void lv_pipe_bye(LvPipe *p, LvOut out, void *to);
int lv_seal(LvPipe *p, uint8_t *packet, int kind, uint32_t seq, const void *body, int bytes);   /* builds one, returns its size */

#ifdef __cplusplus
}
#endif
