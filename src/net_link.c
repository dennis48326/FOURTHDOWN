/* See net_link.h. Settings for tests: NFL_NET_DELAY=<ms>[:<up to so much more>] and NFL_NET_LOSS=<percent>, both on what
 * this side sends. Everything runs on the game's thread. */
#define _CRT_RAND_S
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "net_link.h"

#define NL_MAGIC 0x4B354E46u            /* "FN5K" */
#define NL_BODY 1100
#define NL_QUEUE 256
#define NL_HELD 512

enum { K_HELLO = 1, K_REFUSE, K_OFFER, K_GOT, K_GAME, K_CHECKS, K_BYE };

#pragma pack(push, 1)
typedef struct { uint32_t magic, token; uint8_t kind; uint32_t sent, echo; uint16_t held; } Head;   /* the last three: for the ping */
typedef struct { Head h; uint8_t body[NL_BODY]; } Packet;
#pragma pack(pop)

typedef struct { int bytes; uint8_t data[NL_BODY]; } Item;

static struct {
    SOCKET s;
    int open, host, known, offered, agreed, gone;
    struct sockaddr_in to;
    uint32_t token;                     /* the host's secret number: in every packet after the hello */
    NlPlayer me, other;
    uint8_t agreement[NL_AGREEMENT];
    ULONGLONG said;                     /* when hello / offer was last sent */
    Item q[NL_QUEUE];
    unsigned q_in, q_out;
    NlChecks c[32];
    unsigned c_in, c_out;
    uint32_t peer_clock;
    ULONGLONG peer_clock_at;
    int delay, jitter, loss;
    struct { ULONGLONG at; int bytes; Packet p; } held[NL_HELD];
    uint32_t sent, sent_bytes, lost, got, refused, ping, ping_max;
} L;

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
    if (!L.open || !L.to.sin_port || bytes < 0 || bytes > NL_BODY) return 0;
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

int nl_open(int port, const char *peer, const NlPlayer *me)
{
    WSADATA w;
    struct sockaddr_in at;
    u_long on = 1;
    DWORD off = 0, ret;
    int room = 1 << 18;
    const char *e;

    memset(&L, 0, sizeof L);
    if (WSAStartup(MAKEWORD(2, 2), &w)) return 0;
    L.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (L.s == INVALID_SOCKET) return 0;
    memset(&at, 0, sizeof at);
    at.sin_family = AF_INET;
    at.sin_port = htons((u_short)port);
    e = getenv("NFL_NET_BIND");         /* tests: 127.0.0.1 keeps it on this PC */
    if (e && *e) inet_pton(AF_INET, e, &at.sin_addr);
    if (bind(L.s, (const struct sockaddr *)&at, sizeof at)) {
        fprintf(stderr, "[NET] port %d cannot be used (%d)\n", port, WSAGetLastError());
        closesocket(L.s);
        return 0;
    }
    ioctlsocket(L.s, FIONBIO, &on);
    setsockopt(L.s, SOL_SOCKET, SO_RCVBUF, (const char *)&room, sizeof room);
    WSAIoctl(L.s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &ret, NULL, NULL);    /* SIO_UDP_CONNRESET: a peer that is
                                                                                             * not there yet is no error */
    L.host = !peer;
    L.me = *me;
    if (peer) {
        char name[256];
        struct addrinfo hint, *r = NULL;
        char *colon;
        strncpy(name, peer, sizeof name - 1);
        name[sizeof name - 1] = 0;
        colon = strrchr(name, ':');
        if (colon) *colon = 0;
        memset(&hint, 0, sizeof hint);
        hint.ai_family = AF_INET;
        hint.ai_socktype = SOCK_DGRAM;
        if (!colon || getaddrinfo(name, colon + 1, &hint, &r) || !r) {
            fprintf(stderr, "[NET] no such address: %s\n", peer);
            closesocket(L.s);
            return 0;
        }
        memcpy(&L.to, r->ai_addr, sizeof L.to);
        freeaddrinfo(r);
    } else {
        do L.token = random32(); while (!L.token);
    }
    e = getenv("NFL_NET_DELAY");
    if (e) sscanf(e, "%d:%d", &L.delay, &L.jitter);
    e = getenv("NFL_NET_LOSS");
    if (e) L.loss = (int)(atof(e) * 10);
    L.open = 1;
    return 1;
}

void nl_close(void)
{
    int i;
    if (!L.open) return;
    if (L.known && !L.gone)
        for (i = 0; i < 3; ++i) send_packet(K_BYE, NULL, 0);
    closesocket(L.s);
    WSACleanup();
    L.open = 0;
}

int nl_is_host(void) { return L.host; }
const NlPlayer *nl_peer(void) { return L.open && L.known ? &L.other : NULL; }
int nl_gone(void) { return L.gone; }

static int same_game(const NlPlayer *p)
{
    return p->protocol == L.me.protocol && p->game == L.me.game;
}

static void take(const Packet *p, int bytes, const struct sockaddr_in *from)
{
    const ULONGLONG t = now_ms();
    const int same = from->sin_addr.s_addr == L.to.sin_addr.s_addr && from->sin_port == L.to.sin_port;

    if (L.host && p->h.kind == K_HELLO && bytes == sizeof(NlPlayer)) {
        NlPlayer other;
        memcpy(&other, p->body, sizeof other);
        other.name[15] = 0;
        if (L.known) return;            /* one opponent; whoever else asks gets no answer */
        L.to = *from;
        if (!same_game(&other)) {
            send_packet(K_REFUSE, NULL, 0);
            memset(&L.to, 0, sizeof L.to);
            return;
        }
        L.other = other;
        L.known = 1;
        return;
    }
    if (!same) { ++L.refused; return; }
    if (!L.host && !L.token) {
        if (p->h.kind == K_OFFER && p->h.token) L.token = p->h.token;
        else if (p->h.kind == K_REFUSE) {
            fprintf(stderr, "[NET] refused: the other side has another version of the game or the port\n");
            L.gone = 1;
            return;
        } else return;
    }
    if (p->h.token != L.token) { ++L.refused; return; }
    ++L.got;
    L.peer_clock = p->h.sent;
    L.peer_clock_at = t;
    if (p->h.echo) {
        const uint32_t trip = (uint32_t)t - p->h.echo - p->h.held;
        if (trip < 60000) { L.ping = L.ping ? (L.ping * 7 + trip * 16) / 8 : trip * 16; if (trip > L.ping_max) L.ping_max = trip; }
    }
    switch (p->h.kind) {
    case K_OFFER:
        if (L.host || bytes != sizeof(NlPlayer) + NL_AGREEMENT) return;
        if (!L.agreed) {
            memcpy(&L.other, p->body, sizeof L.other);
            L.other.name[15] = 0;
            memcpy(L.agreement, p->body + sizeof(NlPlayer), NL_AGREEMENT);
            L.known = L.agreed = 1;
        }
        send_packet(K_GOT, NULL, 0);
        return;
    case K_GOT:
        if (L.offered) L.agreed = 1;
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
        L.gone = 1;
        return;
    }
}

void nl_pump(void)
{
    const ULONGLONG t = now_ms();
    int n;
    if (!L.open) return;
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
        if (bytes >= (int)sizeof p.h && p.h.magic == NL_MAGIC) take(&p, bytes - (int)sizeof p.h, &from);
    }
    if (L.agreed || L.gone || t - L.said < 100) return;
    L.said = t;
    if (!L.host) send_packet(K_HELLO, &L.me, sizeof L.me);
    else if (L.offered) {
        uint8_t b[sizeof(NlPlayer) + NL_AGREEMENT];
        memcpy(b, &L.me, sizeof L.me);
        memcpy(b + sizeof L.me, L.agreement, NL_AGREEMENT);
        send_packet(K_OFFER, b, sizeof b);
    }
}

void nl_offer(const void *agreement) { memcpy(L.agreement, agreement, NL_AGREEMENT); L.offered = 1; }

int nl_agreed(void *agreement)
{
    if (L.agreed) memcpy(agreement, L.agreement, NL_AGREEMENT);
    return L.agreed;
}

int nl_send(const void *data, int bytes) { flush_held(); return send_packet(K_GAME, data, bytes); }

int nl_recv(void *data, int room)
{
    int n;
    if (L.q_in == L.q_out) nl_pump();
    if (L.q_in == L.q_out) return 0;
    n = min(L.q[L.q_out % NL_QUEUE].bytes, room);
    memcpy(data, L.q[L.q_out++ % NL_QUEUE].data, n);
    return n;
}

void nl_send_checks(const NlChecks *c) { send_packet(K_CHECKS, c, sizeof *c); }

int nl_recv_checks(NlChecks *c)
{
    if (L.c_in == L.c_out) return 0;
    *c = L.c[L.c_out++ % 32];
    return 1;
}

void nl_stats(char *text, int room)
{
    snprintf(text, room, "ping %u ms (most %u), sent %u packets / %u KB, %u of them lost on purpose, received %u, ignored %u", L.ping / 16, L.ping_max,
             L.sent, L.sent_bytes / 1024, L.lost, L.got, L.refused);
    L.ping_max = 0;
}
