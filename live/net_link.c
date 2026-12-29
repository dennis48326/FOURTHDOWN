/* See net_link.h. Settings for tests: NFL_NET_DELAY=<ms>[:<up to so much more>] and NFL_NET_LOSS=<percent>, both on what
 * this side sends. */
#define _CRT_RAND_S
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "live_game.h"
#include "net_link.h"
#include "live_proto.h"

#define NL_MAGIC 0x4B354E46u            /* "FN5K" */
#define NL_BODY 1100
#define NL_QUEUE 256
#define NL_HELD 512

#define NL_DIRECT 2500                  /* ms to find a direct way before the server has to pass the packets on */
#define NL_AGAIN 200                    /* ms between two hellos, signs of life, offers */
#define NL_ANSWER 12000                 /* ms a guest calls before giving up */
#define NL_ALIVE 15000                  /* ms without a word before the match: gone. In the match the game decides that. */

enum { K_HELLO = 1, K_REFUSE, K_OFFER, K_GOT, K_GAME, K_CHECKS, K_BYE, K_WELCOME, K_ALIVE, K_PUNCH };

#pragma pack(push, 1)
typedef struct { uint32_t magic, token; uint8_t kind; uint32_t sent, echo; uint16_t held; } Head;   /* the last three: for the ping */
typedef struct { Head h; uint8_t body[NL_BODY]; } Packet;
#pragma pack(pop)

typedef struct { int bytes; uint8_t data[NL_BODY]; } Item;

static struct {
    SOCKET s;
    NlState state;
    NlReason why;
    int host, port, offered, ready, peer_ready;
    struct sockaddr_in to;
    uint32_t token;                     /* the host's secret number: in every packet after the hello */
    NlPlayer me, other;
    char about[16];
    uint8_t agreement[NL_AGREEMENT];
    ULONGLONG said, heard, since;       /* when something was last sent on our own, heard, and the calling began */
    Item q[NL_QUEUE];
    unsigned q_in, q_out;
    NlChecks c[32];
    unsigned c_in, c_out;
    uint32_t peer_clock;
    ULONGLONG peer_clock_at;
    int delay, jitter, loss;
    struct { ULONGLONG at; int bytes; Packet p; } held[NL_HELD];
    uint32_t sent, sent_bytes, lost, got, refused, ping, ping_max;
    int pinged;
    /* a match the server brought about */
    int met, side, relayed, places;
    uint8_t key[16];
    struct sockaddr_in server, direct;  /* direct: where the other side's own packets come from */
    LvPlace at[4];
    LvMeet meet;
    ULONGLONG both, asked, alive;              /* since when both are there, when we last asked and knocked */
} L;
static SRWLOCK s_lock = SRWLOCK_INIT;   /* everything above */
static HANDLE s_thread;
static volatile LONG s_stop;

#define OPEN (L.state != NL_CLOSED)
#define LOCKED(what) do { AcquireSRWLockExclusive(&s_lock); what; ReleaseSRWLockExclusive(&s_lock); } while (0)

static ULONGLONG now_ms(void) { return GetTickCount64(); }
static uint32_t random32(void) { unsigned v = 0; rand_s(&v); return v; }

static void put(const Packet *p, int bytes)
{
    sendto(L.s, (const char *)p, bytes, 0, (const struct sockaddr *)&L.to, sizeof L.to);
}

static void flush_held(void)
{
    const ULONGLONG t = now_ms();
    int i;
    if (!L.delay && !L.jitter) return;
    for (i = 0; i < NL_HELD; ++i)
        if (L.held[i].bytes && L.held[i].at <= t) {
            put(&L.held[i].p, L.held[i].bytes);
            L.held[i].bytes = 0;
        }
}

static int send_packet(int kind, const void *body, int bytes)
{
    const ULONGLONG t = now_ms();
    Packet p;
    int i;
    if (!OPEN || !L.to.sin_port || bytes < 0 || bytes > NL_BODY) return 0;
    p.h.magic = NL_MAGIC;
    p.h.token = L.token;
    p.h.kind = (uint8_t)kind;
    p.h.sent = (uint32_t)t;
    p.h.echo = L.peer_clock;
    p.h.held = (uint16_t)(L.peer_clock ? min(t - L.peer_clock_at, 65535) : 0);
    if (bytes) memcpy(p.body, body, bytes);
    bytes += sizeof p.h;
    ++L.sent;
    L.sent_bytes += bytes + 28;
    if (kind != K_BYE) {
        if (L.loss && (int)(random32() % 1000) < L.loss) { ++L.lost; return 1; }
        if (L.delay || L.jitter)
            for (i = 0; i < NL_HELD; ++i)
                if (!L.held[i].bytes) {
                    L.held[i].at = t + L.delay + (L.jitter ? random32() % (L.jitter + 1) : 0);
                    L.held[i].bytes = bytes;
                    L.held[i].p = p;
                    return 1;
                }
    }
    put(&p, bytes);
    return 1;
}

static void pump(void);
static DWORD WINAPI net_thread(LPVOID unused)
{
    (void)unused;
    while (!s_stop) {
        WSAPOLLFD p;
        p.fd = L.s;
        p.events = POLLRDNORM;
        p.revents = 0;
        WSAPoll(&p, 1, 5);              /* (held packets go out within 5 ms of their time) */
        LOCKED(pump());
    }
    return 0;
}

static void ascii(char *to, const uint16_t *name)
{
    int i;
    for (i = 0; i < 15 && name[i]; ++i) to[i] = name[i] >= 32 && name[i] < 127 ? (char)name[i] : '?';
    to[i] = 0;
}

/* A name as the game shows it: ended, nothing its font does not have. */
static void clean(uint16_t *name)
{
    int i;
    for (i = 0; i < 15 && name[i]; ++i) if (name[i] < 32 || name[i] > 126) name[i] = '?';
    for (; i < 16; ++i) name[i] = 0;
    if (!name[0]) name[0] = '?';
}

static int fail(NlReason why) { L.why = why; closesocket(L.s); WSACleanup(); return 0; }

static int start(const NlPlayer *me, NlState state)
{
    const char *e = live_env("NET_DELAY");
    L.me = *me;
    clean(L.me.name);
    if (e) sscanf(e, "%d:%d", &L.delay, &L.jitter);
    e = live_env("NET_LOSS");
    if (e) L.loss = (int)(atof(e) * 10);
    L.why = NL_NONE;
    L.since = L.heard = now_ms();
    s_stop = 0;
    LOCKED(L.state = state);
    s_thread = CreateThread(NULL, 0, net_thread, NULL, 0, NULL);
    return 1;
}

static int open_socket(int port)
{
    WSADATA w;
    struct sockaddr_in at;
    u_long on = 1;
    DWORD off = 0, ret;
    int room = 1 << 18;
    const char *e;

    memset(&L, 0, sizeof L);
    L.why = NL_NO_PORT;
    if (WSAStartup(MAKEWORD(2, 2), &w)) return 0;
    L.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (L.s == INVALID_SOCKET) { WSACleanup(); return 0; }
    memset(&at, 0, sizeof at);
    at.sin_family = AF_INET;
    at.sin_port = htons((u_short)port);
    e = live_env("NET_BIND");         /* tests: 127.0.0.1 keeps it on this PC */
    if (e && *e) inet_pton(AF_INET, e, &at.sin_addr);
    if (bind(L.s, (const struct sockaddr *)&at, sizeof at)) {
        fprintf(stderr, "[NET] port %d cannot be used (%d)\n", port, WSAGetLastError());
        return fail(NL_NO_PORT);
    }
    ioctlsocket(L.s, FIONBIO, &on);
    setsockopt(L.s, SOL_SOCKET, SO_RCVBUF, (const char *)&room, sizeof room);
    WSAIoctl(L.s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &ret, NULL, NULL);    /* SIO_UDP_CONNRESET: a peer that is
                                                                                             * not there yet is no error */
    return 1;
}

int nl_open(int port, const char *peer, const NlPlayer *me)
{
    nl_close();
    if (!open_socket(port)) return 0;
    L.host = !peer;
    L.port = port;
    if (peer) {
        char name[256], number[16];
        struct addrinfo hint, *r = NULL;
        char *colon;
        snprintf(name, sizeof name, "%s", peer);
        snprintf(number, sizeof number, "%d", NL_PORT);
        colon = strrchr(name, ':');
        if (colon) { *colon = 0; snprintf(number, sizeof number, "%s", colon + 1); }
        memset(&hint, 0, sizeof hint);
        hint.ai_family = AF_INET;
        hint.ai_socktype = SOCK_DGRAM;
        if (!name[0] || atoi(number) < 1 || atoi(number) > 65535 || getaddrinfo(name, number, &hint, &r) || !r) {
            fprintf(stderr, "[NET] no such address: %s\n", peer);
            return fail(NL_NO_ADDRESS);
        }
        memcpy(&L.to, r->ai_addr, sizeof L.to);
        freeaddrinfo(r);
    } else {
        do L.token = random32(); while (!L.token);
    }
    return start(me, peer ? NL_CALLING : NL_WAITING);
}

int nl_open_met(uint32_t server_ip, uint16_t server_port, const uint8_t key[16], int host, const NlPlayer *me)
{
    char own[512], *one, *next;
    struct sockaddr_in at;
    int size = sizeof at;
    nl_close();
    if (!open_socket(0)) return 0;
    getsockname(L.s, (struct sockaddr *)&at, &size);
    L.met = 1;
    L.host = host;
    L.port = ntohs(at.sin_port);
    memcpy(L.key, key, 16);
    L.server.sin_family = AF_INET;
    L.server.sin_addr.s_addr = server_ip;
    L.server.sin_port = server_port;
    L.meet.magic = LV_MEET_MAGIC;
    memcpy(L.meet.key, key, 16);
    L.meet.side = (uint8_t)!host;
    nl_own_addresses(own, sizeof own);
    if (at.sin_addr.s_addr) own[0] = 0;                 /* (NFL_NET_BIND) */
    for (one = own; *one && L.meet.places < 3; one = next) {
        next = one + strcspn(one, "\n");
        if (*next) *next++ = 0;
        if (inet_pton(AF_INET, one, &L.meet.own[L.meet.places].ip) == 1) L.meet.own[L.meet.places++].port = at.sin_port;
    }
    do L.token = random32(); while (!L.token);
    return start(me, host ? NL_WAITING : NL_CALLING);
}
int nl_relayed(void) { return L.relayed; }

void nl_close(void)
{
    HANDLE t = NULL;
    int i;
    AcquireSRWLockExclusive(&s_lock);
    if (OPEN) {
        if (L.state == NL_CONNECTED || L.state == NL_AGREED)
            for (i = 0; i < 3; ++i) send_packet(K_BYE, NULL, 0);
        L.state = NL_CLOSED;
        s_stop = 1;
        t = s_thread;
        s_thread = NULL;
    }
    ReleaseSRWLockExclusive(&s_lock);
    if (!t) return;
    WaitForSingleObject(t, 1000);
    CloseHandle(t);
    closesocket(L.s);
    WSACleanup();
}

NlState nl_state(void) { return L.state; }
NlReason nl_reason(char *name)
{
    NlReason why;
    LOCKED(why = L.why; if (name) memcpy(name, L.about, sizeof L.about));
    return why;
}
int nl_is_host(void) { return L.host; }
int nl_port(void) { return L.port; }
int nl_ping(void) { return L.pinged ? (int)((L.ping + 8) / 16) : -1; }
void nl_ready(int on) { LOCKED(if (L.ready != on) { L.ready = on; L.said = 0; }); }
int nl_peer_ready(void) { return L.peer_ready; }
void nl_me(NlPlayer *p) { LOCKED(*p = L.me); }
int nl_peer(NlPlayer *p)
{
    int known;
    LOCKED(known = L.state == NL_CONNECTED || L.state == NL_AGREED || L.state == NL_GONE; if (p) *p = L.other);
    return known;
}
int nl_gone(void) { return L.state == NL_GONE; }

/* The other side is gone. A host without an agreement waits for the next one, under another number. */
static void gone(NlReason why)
{
    L.why = why;
    ascii(L.about, L.other.name);
    fprintf(stderr, "[NET] %s: reason %d\n", L.about[0] ? L.about : "the other side", why);
    if (!L.host || L.met || L.state == NL_AGREED) { L.state = NL_GONE; return; }
    L.state = NL_WAITING;
    L.offered = L.peer_ready = 0;
    L.ping = L.peer_clock = L.pinged = 0;
    memset(&L.to, 0, sizeof L.to);
    memset(L.held, 0, sizeof L.held);
    do L.token = random32(); while (!L.token);
}

/* Somebody would like to join (his address is in L.to when it is the one we play with). */
static void hello(const Packet *p, int bytes, const struct sockaddr_in *from, int same)
{
    const struct sockaddr_in was = L.to;
    const uint32_t token = L.token;
    NlPlayer other;
    NlReason no = NL_NONE;
    uint8_t answer[1 + sizeof(NlPlayer)];

    memset(&other, 0, sizeof other);
    if (bytes < 4) return;
    memcpy(&other, p->body, min(bytes, (int)sizeof other));
    if (L.state != NL_WAITING) {
        if (same) { if (L.state == NL_CONNECTED || L.met) send_packet(K_WELCOME, &L.me, sizeof L.me); return; }  /* it was lost: again */
        no = NL_BUSY;
    } else if (other.protocol != L.me.protocol || bytes != sizeof other) no = NL_VERSION;
    else if (other.game != L.me.game) no = NL_GAME;
    else if (other.data != L.me.data) no = NL_DATA;
    L.to = *from;
    if (no) {
        answer[0] = (uint8_t)no;
        memcpy(answer + 1, &L.me, sizeof L.me);
        L.token = 0;
        send_packet(K_REFUSE, answer, sizeof answer);
        L.token = token;
        L.to = was;
        if (no != NL_BUSY) {
            L.why = no;
            L.about[0] = 0;
            if (bytes == sizeof other) { clean(other.name); ascii(L.about, other.name); }
        }
        return;
    }
    clean(other.name);
    L.other = other;
    L.state = L.met ? NL_AGREED : NL_CONNECTED;
    L.why = NL_NONE;
    L.about[0] = 0;
    L.peer_ready = 0;
    L.heard = now_ms();
    send_packet(K_WELCOME, &L.me, sizeof L.me);
}

static int is(const struct sockaddr_in *a, const struct sockaddr_in *b) { return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port; }

/* From here on this is the way to the other side. */
static void way(const struct sockaddr_in *to, int relayed)
{
    char a[32] = "";
    if (is(to, &L.to)) return;
    L.to = *to;
    L.relayed = relayed;
    inet_ntop(AF_INET, &to->sin_addr, a, sizeof a);
    fprintf(stderr, "[NET] the match goes %s\n", relayed ? "through the server" : "directly to the other side");
}

/* Knocks at an address: it opens our own router for what comes from there, and shows the other side where we are.
 * heard = his have reached us. Not lost on purpose, not delayed. */
static void knock(const struct sockaddr_in *to, int heard)
{
    struct { Head h; uint8_t key[16], side, heard; } p;
    memset(&p, 0, sizeof p);
    p.h.magic = NL_MAGIC;
    p.h.kind = K_PUNCH;
    memcpy(p.key, L.key, 16);
    p.side = L.meet.side;
    p.heard = (uint8_t)heard;
    sendto(L.s, (const char *)&p, sizeof p.h + 18, 0, (const struct sockaddr *)to, sizeof *to);
}
static void knocked(const Packet *p, int bytes, const struct sockaddr_in *from)
{
    if (!L.met || bytes != 18 || !lv_same(p->body, L.key, 16) || p->body[16] == L.meet.side) return;
    if (is(from, &L.server)) return;
    if (!L.direct.sin_port) L.direct = *from;
    if (!is(from, &L.direct)) return;
    if (!p->body[17]) knock(from, 1);
    else if (!live_env("NET_RELAY")) way(from, 0);    /* he hears us, we hear him (tests: NFL_NET_RELAY=1 only through the server) */
}

/* The server's answer: where the other side is. */
static void met(const LvMet *m)
{
    if (!L.met || !lv_same(m->key, L.key, 16) || !m->places) return;
    if (!L.both) L.both = now_ms();
    L.places = min(m->places, 4);
    memcpy(L.at, m->at, sizeof L.at);
}

/* Until there is a direct way, and a while longer when there is none. */
static void look_for_him(ULONGLONG t)
{
    int i;
    if (t - L.asked < 100 || (L.to.sin_port && (!L.relayed || t - L.both > 20000))) return;
    L.asked = t;
    sendto(L.s, (const char *)&L.meet, sizeof L.meet, 0, (const struct sockaddr *)&L.server, sizeof L.server);
    if (!L.both) return;
    for (i = 0; i < L.places; ++i) {
        struct sockaddr_in to = L.server;
        to.sin_addr.s_addr = L.at[i].ip;
        to.sin_port = L.at[i].port;
        knock(&to, 0);
    }
    if (L.direct.sin_port) knock(&L.direct, 1);
    if (!L.to.sin_port && t - L.both > NL_DIRECT) way(&L.server, 1);
}

static void take(const Packet *p, int bytes, const struct sockaddr_in *from)
{
    const ULONGLONG t = now_ms();
    int same = is(from, &L.to);

    if (L.state == NL_GONE) return;
    if (p->h.kind == K_PUNCH) { knocked(p, bytes, from); return; }
    if (L.met) {                        /* he may have found the direct way before us, or the other way round */
        same = is(from, &L.server) || is(from, &L.direct);
        if (!same) { ++L.refused; return; }
        if (!L.to.sin_port) way(from, is(from, &L.server));
    }
    if (p->h.kind == K_HELLO) { if (L.host) hello(p, bytes, from, same); return; }
    if (!same) { ++L.refused; return; }
    if (L.state == NL_CALLING) {
        if (p->h.kind == K_REFUSE && bytes == 1 + sizeof(NlPlayer)) {
            memcpy(&L.other, p->body + 1, sizeof L.other);
            clean(L.other.name);
            gone(p->body[0] >= NL_VERSION && p->body[0] <= NL_BUSY ? (NlReason)p->body[0] : NL_VERSION);
            return;
        }
        if (p->h.kind != K_WELCOME || bytes != sizeof(NlPlayer) || !p->h.token) return;
        L.token = p->h.token;
        memcpy(&L.other, p->body, sizeof L.other);
        clean(L.other.name);
        L.state = L.met ? NL_AGREED : NL_CONNECTED;
    }
    if (p->h.token != L.token) { ++L.refused; return; }
    ++L.got;
    L.heard = t;
    L.peer_clock = p->h.sent;
    L.peer_clock_at = t;
    if (p->h.echo) {
        const uint32_t trip = (uint32_t)t - p->h.echo - p->h.held;
        if (trip < 60000) { L.ping = L.pinged ? (L.ping * 7 + trip * 16) / 8 : trip * 16; L.pinged = 1; if (trip > L.ping_max) L.ping_max = trip; }
    }
    switch (p->h.kind) {
    case K_ALIVE:
        if (bytes == 1) L.peer_ready = p->body[0] != 0;
        return;
    case K_OFFER:
        if (L.host || bytes != NL_AGREEMENT) return;
        if (L.state == NL_CONNECTED) {
            if (!L.ready) return;       /* he left the main menu again: the host keeps offering */
            memcpy(L.agreement, p->body, NL_AGREEMENT);
            L.state = NL_AGREED;
        }
        send_packet(K_GOT, NULL, 0);
        return;
    case K_GOT:
        if (L.offered && L.state == NL_CONNECTED) L.state = NL_AGREED;
        return;
    case K_GAME:
        if (bytes < 1 || bytes > 1024 || L.q_in - L.q_out >= NL_QUEUE) return;
        L.q[L.q_in % NL_QUEUE].bytes = bytes;
        memcpy(L.q[L.q_in++ % NL_QUEUE].data, p->body, bytes);
        return;
    case K_CHECKS:
        if (bytes == sizeof(NlChecks) && L.c_in - L.c_out < 32) memcpy(&L.c[L.c_in++ % 32], p->body, sizeof(NlChecks));
        return;
    case K_BYE:
        gone(NL_LEFT);
        return;
    }
}

static void pump(void)
{
    const ULONGLONG t = now_ms();
    int n;
    if (!OPEN) return;
    flush_held();
    for (n = 0; n < 1000; ++n) {
        Packet p;
        struct sockaddr_in from;
        int room = sizeof from;
        const int bytes = recvfrom(L.s, (char *)&p, sizeof p, 0, (struct sockaddr *)&from, &room);
        if (bytes == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAEMSGSIZE) continue;
            break;
        }
        if (L.met && bytes == sizeof(LvMet) && p.h.magic == LV_MEET_MAGIC && is(&from, &L.server)) met((const LvMet *)&p);
        else if (bytes >= (int)sizeof p.h && p.h.magic == NL_MAGIC) take(&p, bytes - (int)sizeof p.h, &from);
    }
    if (L.met && L.state != NL_GONE) look_for_him(now_ms());
    if ((L.state == NL_CALLING || (L.met && L.state == NL_WAITING)) && t - L.since > NL_ANSWER) gone(NL_NO_ANSWER);
    if (L.state == NL_CONNECTED && now_ms() - L.heard > NL_ALIVE) gone(NL_SILENT);      /* (not t: what came just now was heard after it) */
    if (t - L.said < NL_AGAIN) return;
    L.said = t;
    if (L.state == NL_CALLING) send_packet(K_HELLO, &L.me, sizeof L.me);
    if (L.state == NL_CONNECTED) {
        const uint8_t ready = (uint8_t)L.ready;
        send_packet(K_ALIVE, &ready, 1);
        if (L.offered) send_packet(K_OFFER, L.agreement, NL_AGREEMENT);
    }
    if (L.met && L.state == NL_AGREED && t - L.alive > 2000) {      /* keeps the routers open while the match loads */
        const uint8_t ready = 1;
        L.alive = t;
        send_packet(K_ALIVE, &ready, 1);
    }
}

void nl_offer(const void *agreement) { LOCKED(memcpy(L.agreement, agreement, NL_AGREEMENT); L.offered = L.state == NL_CONNECTED; L.said = 0); }

int nl_agreed(void *agreement)
{
    int yes;
    LOCKED(yes = L.state == NL_AGREED; if (yes) memcpy(agreement, L.agreement, NL_AGREEMENT));
    return yes;
}

int nl_send(const void *data, int bytes)
{
    int sent;
    LOCKED(flush_held(); sent = send_packet(K_GAME, data, bytes));
    return sent;
}

int nl_recv(void *data, int room)
{
    int n = 0;
    AcquireSRWLockExclusive(&s_lock);
    if (L.q_in == L.q_out) pump();
    if (L.q_in != L.q_out) {
        n = min(L.q[L.q_out % NL_QUEUE].bytes, room);
        memcpy(data, L.q[L.q_out++ % NL_QUEUE].data, n);
    }
    ReleaseSRWLockExclusive(&s_lock);
    return n;
}

void nl_send_checks(const NlChecks *c) { LOCKED(send_packet(K_CHECKS, c, sizeof *c)); }

int nl_recv_checks(NlChecks *c)
{
    int is;
    LOCKED(is = L.c_in != L.c_out; if (is) *c = L.c[L.c_out++ % 32]);
    return is;
}

void nl_own_addresses(char *text, int room)
{
    ULONG bytes = 32768;
    IP_ADAPTER_ADDRESSES *all = malloc(bytes), *a;
    int pass, at = 0;
    text[0] = 0;
    if (all && !GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                     NULL, all, &bytes))
        for (pass = 0; pass < 2 && !(pass && at); ++pass)          /* (those without a way out are virtual ones mostly) */
            for (a = all; a; a = a->Next) {
                IP_ADAPTER_UNICAST_ADDRESS *u;
                if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || (a->FirstGatewayAddress != NULL) == pass) continue;
                for (u = a->FirstUnicastAddress; u; u = u->Next) {
                    char one[32];
                    const struct sockaddr_in *in = (const struct sockaddr_in *)u->Address.lpSockaddr;
                    if (inet_ntop(AF_INET, &in->sin_addr, one, sizeof one) && at + 34 < room && strncmp(one, "169.254.", 8))
                        at += snprintf(text + at, room - at, "%s%s", at ? "\n" : "", one);
                }
            }
    free(all);
}

void nl_explain(char *text, int room)
{
    char who[16];
    const NlReason why = nl_reason(who);
    if (!who[0]) strcpy(who, "The other player");
    switch (why) {
    case NL_LEFT: snprintf(text, room, "%s has left.", who); break;
    case NL_SILENT: snprintf(text, room, "The connection to %s was lost.", who); break;
    case NL_NO_ANSWER:
        if (L.met) { snprintf(text, room, "%s could not be reached.", who); break; }
        snprintf(text, room, "No answer from that address. Is the other player hosting? Check the address, and that Windows' firewall there lets the game through.");
        break;
    case NL_VERSION: snprintf(text, room, "%s has a different version of this port. Both players need the same one.", who); break;
    case NL_GAME: snprintf(text, room, "%s has a different release of the game (default.xbe is not the same).", who); break;
    case NL_DATA: snprintf(text, room, "%s has different game data, for example a changed roster. Both players need the same files.", who); break;
    case NL_BUSY: snprintf(text, room, "%s is already playing with somebody else.", who); break;
    case NL_NO_PORT: snprintf(text, room, "This port cannot be used: another program, or another copy of the game, has it."); break;
    case NL_NO_ADDRESS: snprintf(text, room, "There is no such address."); break;
    default: text[0] = 0;
    }
}

void nl_stats(char *text, int room)
{
    LOCKED(snprintf(text, room, "ping %u ms (most %u), sent %u packets / %u KB, %u of them lost on purpose, received %u, ignored %u", L.ping / 16, L.ping_max,
             L.sent, L.sent_bytes / 1024, L.lost, L.got, L.refused); L.ping_max = 0);
}
