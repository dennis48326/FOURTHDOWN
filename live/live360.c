/* See live360.h. */
#define FD_SETSIZE 256
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "live360.h"
#include "live_game.h"
#include "live_link.h"

#define L3_HOSTS 32
#define L3_FRIENDS 100                  /* as many as Xbox Live had */
#define L3_AGAIN 20000                  /* ms until it tries once more */
#define L3_MOST (4 << 20)               /* bytes the game does not take */
#define L3_PEERS 64                     /* ports of other players */
#define L3_BOUND 16
#define L3_INVITES 32

typedef struct { char host[200]; uint16_t port, here; SOCKET s; } Host;
typedef struct {
    SOCKET s;
    uint8_t wire, opened, ended;        /* ended: the server has nothing more to say */
    char what[210];
    uint8_t up[LV_WIRE_PART];           /* to the server, */
    int up_bytes;
    uint8_t *down;                      /* and to the game */
    int down_bytes, down_room;
} Wire;

typedef struct { SOCKET s; uint64_t xuid; uint16_t port, here; ULONGLONG used; } Peer;

static struct {
    char server[256], name[16];
    void (*changed)(int);
    int on, decided;
    uint64_t xuid;
    Host host[L3_HOSTS];
    int hosts;
    L3Friend friend_[L3_FRIENDS];
    int friends;
    LvInviteDo invite[L3_INVITES];      /* to be sent */
    int invites;
    Peer peer[L3_PEERS];
    int peers;
    struct { uint16_t port, here; } bound[L3_BOUND];
    int bounds;
    /* only the thread's: */
    Wire wire[LV_WIRES];
    uint8_t next;
    double may;                         /* messages now: the server signs out who says more than 30 a second */
    ULONGLONG at;
} G;
static SRWLOCK s_lock = SRWLOCK_INIT;
static HANDLE s_thread;
static volatile LONG s_stop;
#define LOCKED(what) do { AcquireSRWLockExclusive(&s_lock); what; ReleaseSRWLockExclusive(&s_lock); } while (0)

static int say(int kind, const void *body, int bytes)
{
    const ULONGLONG t = GetTickCount64();
    G.may += (double)(t - G.at) * 0.025;
    if (G.may > 100) G.may = 100;
    G.at = t;
    if (G.may < 1 || !ll_send(kind, body, bytes)) return 0;
    G.may -= 1;
    return 1;
}

static int say_wire(const Wire *w, int what, const void *data, int bytes)
{
    uint8_t b[LV_BODY];
    LvWire h;
    h.wire = w->wire;
    h.what = (uint8_t)what;
    memcpy(b, &h, sizeof h);
    memcpy(b + sizeof h, data, bytes);
    return say(LV_WIRE, b, (int)sizeof h + bytes);
}

static void end(Wire *w, int tell)
{
    if (tell && w->opened && !w->ended) say_wire(w, LV_W_CLOSE, "", 0);      /* (not said: the server has room for 8, and forgets one with a number used again) */
    closesocket(w->s);
    free(w->down);
    memset(w, 0, sizeof *w);
    w->s = INVALID_SOCKET;
}

static void come_in(const Host *h)
{
    u_long on = 1;
    int i, k, yes = 1;
    const SOCKET s = accept(h->s, NULL, NULL);
    if (s == INVALID_SOCKET) return;
    for (i = 0; i < LV_WIRES && G.wire[i].s != INVALID_SOCKET; ++i) {}
    if (i == LV_WIRES || !G.on) { closesocket(s); return; }
    ioctlsocket(s, FIONBIO, &on);
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&yes, sizeof yes);
    do {                                /* a new number each time: something may still be on its way for the last one */
        ++G.next;
        for (k = 0; k < LV_WIRES && (G.wire[k].s == INVALID_SOCKET || G.wire[k].wire != G.next); ++k) {}
    } while (k < LV_WIRES);
    G.wire[i].s = s;
    G.wire[i].wire = G.next;
    snprintf(G.wire[i].what, sizeof G.wire[i].what, "%s:%u", h->host, h->port);
}

static void wire_run(Wire *w)
{
    int n;
    if (!w->opened) {
        if (!say_wire(w, LV_W_OPEN, w->what, (int)strlen(w->what))) return;
        w->opened = 1;
    }
    for (;;) {
        if (!w->up_bytes && !w->ended) {
            n = recv(w->s, (char *)w->up, sizeof w->up, 0);
            if (!n || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK)) { end(w, 1); return; }
            if (n < 0) break;
            w->up_bytes = n;
        }
        if (!w->up_bytes || !say_wire(w, LV_W_DATA, w->up, w->up_bytes)) break;
        w->up_bytes = 0;
    }
    while (w->down_bytes) {
        n = send(w->s, (const char *)w->down, w->down_bytes, 0);
        if (n <= 0) {
            if (WSAGetLastError() != WSAEWOULDBLOCK) { end(w, 1); return; }
            break;
        }
        w->down_bytes -= n;
        memmove(w->down, w->down + n, w->down_bytes);
    }
    if (w->ended && !w->down_bytes) end(w, 0);
}

static void wired(const uint8_t *b, int bytes)
{
    LvWire h;
    Wire *w = NULL;
    int i;
    if (bytes < (int)sizeof h) return;
    memcpy(&h, b, sizeof h);
    for (i = 0; i < LV_WIRES; ++i) if (G.wire[i].s != INVALID_SOCKET && G.wire[i].wire == h.wire) w = &G.wire[i];
    if (!w) return;
    if (h.what == LV_W_CLOSE) { w->ended = 1; w->up_bytes = 0; return; }
    if (h.what != LV_W_DATA) return;
    bytes -= (int)sizeof h;
    if (w->down_bytes + bytes > w->down_room) {
        const int room = 2 * (w->down_bytes + bytes) + 4096;
        uint8_t *more = room <= L3_MOST ? realloc(w->down, room) : NULL;
        if (!more) { end(w, 1); return; }
        w->down = more;
        w->down_room = room;
    }
    memcpy(w->down + w->down_bytes, b + sizeof h, bytes);
    w->down_bytes += bytes;
}

/* ---- Other players' ports ---- */

static int own_port(SOCKET s)
{
    struct sockaddr_in at;
    int size = sizeof at;
    memset(&at, 0, sizeof at);
    return getsockname(s, (struct sockaddr *)&at, &size) ? 0 : ntohs(at.sin_port);
}

static Peer *peer(uint64_t xuid, uint16_t port)         /* (locked) */
{
    struct sockaddr_in at;
    u_long on = 1;
    DWORD off = 0, ret;
    Peer *p = NULL;
    int i;
    for (i = 0; i < G.peers; ++i) if (G.peer[i].xuid == xuid && G.peer[i].port == port) { G.peer[i].used = GetTickCount64(); return &G.peer[i]; }
    if (G.peers < L3_PEERS) {
        p = &G.peer[G.peers];
        p->s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        memset(&at, 0, sizeof at);
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (p->s == INVALID_SOCKET) return NULL;
        if (bind(p->s, (const struct sockaddr *)&at, sizeof at)) { closesocket(p->s); return NULL; }
        ioctlsocket(p->s, FIONBIO, &on);
        WSAIoctl(p->s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &ret, NULL, NULL);   /* SIO_UDP_CONNRESET */
        p->here = (uint16_t)own_port(p->s);
        ++G.peers;
    } else {                            /* the one not used for longest: from a match long over */
        for (i = 0; i < G.peers; ++i) if (!p || G.peer[i].used < p->used) p = &G.peer[i];
        if (GetTickCount64() - p->used < 60000) return NULL;
    }
    p->xuid = xuid;
    p->port = port;
    p->used = GetTickCount64();
    return p;
}

static void peered(const uint8_t *b, int bytes)         /* for the game */
{
    LvPeer h;
    struct sockaddr_in to;
    int i;
    if (bytes < (int)sizeof h) return;
    memcpy(&h, b, sizeof h);
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    AcquireSRWLockExclusive(&s_lock);
    for (i = 0; i < G.bounds && G.bound[i].port != h.to; ++i) {}        /* (only to the game's own sockets) */
    if (i < G.bounds) {
        const Peer *p = peer(h.xuid, h.from);
        to.sin_port = htons(G.bound[i].here);
        if (p) sendto(p->s, (const char *)b + sizeof h, bytes - (int)sizeof h, 0, (const struct sockaddr *)&to, sizeof to);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

/* Tests: with <env>_NET_DELAY=<ms>, what other players send comes that much later, as from far away. */
static void peered_late(const uint8_t *b, int bytes)    /* (b NULL: only what is due) */
{
    typedef struct Late { struct Late *next; ULONGLONG due; int bytes; uint8_t b[1]; } Late;
    static Late *first, **last = &first;
    static int delay = -1;
    if (delay < 0) { const char *e = live_env("NET_DELAY"); delay = e ? atoi(e) : 0; }
    if (delay <= 0) { if (b) peered(b, bytes); return; }
    if (b && bytes > 0) {
        Late *l = malloc(sizeof *l + bytes);
        if (!l) return;
        l->next = NULL; l->due = GetTickCount64() + delay; l->bytes = bytes;
        memcpy(l->b, b, bytes);
        *last = l; last = &l->next;
    }
    while (first && first->due <= GetTickCount64()) {
        Late *l = first;
        first = l->next;
        if (!first) last = &first;
        peered(l->b, l->bytes);
        free(l);
    }
}

static void peers_run(const fd_set *in)                 /* and from it */
{
    int i, k, n;
    AcquireSRWLockExclusive(&s_lock);
    for (i = 0; i < G.peers; ++i) {
        uint8_t b[LV_PEER_ROOM];
        struct sockaddr_in from;
        int size = sizeof from;
        LvPeer h;
        if (!FD_ISSET(G.peer[i].s, in)) continue;
        while ((n = recvfrom(G.peer[i].s, (char *)b + sizeof h, sizeof b - sizeof h, 0, (struct sockaddr *)&from, &size)) >= 0) {
            for (k = 0; k < G.bounds && G.bound[k].here != ntohs(from.sin_port); ++k) {}
            size = sizeof from;
            if (k == G.bounds) continue;
            h.xuid = G.peer[i].xuid;
            h.from = G.bound[k].port;
            h.to = G.peer[i].port;
            memcpy(b, &h, sizeof h);
            ll_send_loose(LV_PEER, b, n + (int)sizeof h);
        }
    }
    ReleaseSRWLockExclusive(&s_lock);
}

uint16_t l3_peer_port(uint64_t xuid, uint16_t port)
{
    const Peer *p;
    uint16_t here = 0;
    if (!s_thread) return 0;
    LOCKED(p = peer(xuid, port); if (p) here = p->here);
    return here;
}

int l3_peer_at(uint16_t here, uint64_t *xuid, uint16_t *port)
{
    int i, found;
    AcquireSRWLockShared(&s_lock);
    for (i = 0; i < G.peers && G.peer[i].here != here; ++i) {}
    found = i < G.peers;
    if (found) { *xuid = G.peer[i].xuid; *port = G.peer[i].port; }
    ReleaseSRWLockShared(&s_lock);
    return found;
}

void l3_bound(uint16_t port, uint16_t here)
{
    int i;
    AcquireSRWLockExclusive(&s_lock);
    for (i = 0; i < G.bounds && G.bound[i].port != port; ++i) {}
    if (i == L3_BOUND) { memmove(G.bound, G.bound + 1, sizeof G.bound - sizeof G.bound[0]); i = L3_BOUND - 1; }
    G.bound[i].port = port;
    G.bound[i].here = here;
    if (i == G.bounds) ++G.bounds;
    ReleaseSRWLockExclusive(&s_lock);
}

static void friend_is(const uint8_t *b, int bytes)
{
    LvFriendIs m;
    int i;
    if (bytes != sizeof m) return;
    memcpy(&m, b, sizeof m);
    AcquireSRWLockExclusive(&s_lock);
    for (i = 0; i < G.friends && G.friend_[i].xuid != m.xuid; ++i) {}
    if (m.gone) { if (i < G.friends) G.friend_[i] = G.friend_[--G.friends]; }
    else if (i < L3_FRIENDS) {
        if (i == G.friends) ++G.friends;
        G.friend_[i].xuid = m.xuid;
        memcpy(G.friend_[i].name, m.name, 16);
        G.friend_[i].name[15] = 0;
        G.friend_[i].state = m.state;
        G.friend_[i].session = m.session;
    }
    ReleaseSRWLockExclusive(&s_lock);
}

void l3_invite(int what, uint64_t xuid, uint64_t session)
{
    AcquireSRWLockExclusive(&s_lock);
    if (G.on && G.invites < L3_INVITES) {
        LvInviteDo *d = &G.invite[G.invites++];
        d->what = (uint8_t)what;
        d->xuid = xuid;
        d->session = session;
    }
    ReleaseSRWLockExclusive(&s_lock);
}

static void invites_run(void)
{
    LvInviteDo d;
    int more = 1;
    while (more) {
        LOCKED(more = G.invites > 0; if (more) d = G.invite[0]);
        if (!more || !say(LV_INVITE, &d, sizeof d)) return;
        LOCKED(memmove(G.invite, G.invite + 1, --G.invites * sizeof d));
    }
}

static void play(uint32_t p[3]) { p[0] = 1; p[1] = live_game.title; p[2] = 0; }

static void set_on(int on)
{
    char name[16];
    LvPresence p;
    int i;
    if (on) {
        ll_name(name, sizeof name);
        memset(&p, 0, sizeof p);
        p.state = LV_IS_PLAYING;
        G.may = 50;
        G.at = GetTickCount64();
        say(LV_PRESENCE, &p, sizeof p);
        LOCKED(memcpy(G.name, name, sizeof name); G.xuid = ll_xuid(); G.on = G.decided = 1);
    } else {
        for (i = 0; i < LV_WIRES; ++i) if (G.wire[i].s != INVALID_SOCKET) end(&G.wire[i], 0);
        LOCKED(G.on = 0; G.friends = G.invites = 0);
    }
    if (G.changed && !s_stop) G.changed(0);
}

static DWORD WINAPI wires_thread(LPVOID unused)
{
    ULONGLONG lost = 0;
    int i;
    (void)unused;
    if (!ll_open(G.server, live_game.title, "", play)) { LOCKED(G.decided = 1); return 0; }
    while (!s_stop) {
        const LlState st = ll_state();
        fd_set in;
        struct timeval wait = {0, 5000};
        uint8_t b[LV_PEER_ROOM];
        int kind, n, news = 0;
        if ((st == LL_ON) != G.on) set_on(st == LL_ON);
        if (st == LL_FAILED) {
            const int why = ll_why();
            if (!lost) {
                char text[256];
                lost = GetTickCount64();
                ll_explain(text, sizeof text);
                fprintf(stderr, "[LIVE] %s\n", text);
                LOCKED(G.decided = 1);
            }
            /* What only the player can change stays as it is until the next start. */
            if ((why == LV_NO_ANSWER || why == LV_NO_ADDRESS || why == LV_LOST || why == LV_FULL) && GetTickCount64() - lost > L3_AGAIN) {
                lost = 0;
                ll_open(G.server, live_game.title, "", play);
            }
        } else lost = 0;
        FD_ZERO(&in);
        AcquireSRWLockShared(&s_lock);
        for (i = 0; i < G.hosts; ++i) FD_SET(G.host[i].s, &in);
        n = G.hosts;
        for (i = 0; i < G.peers; ++i) FD_SET(G.peer[i].s, &in);
        ReleaseSRWLockShared(&s_lock);
        for (i = 0; i < LV_WIRES && in.fd_count < FD_SETSIZE; ++i)
            if (G.wire[i].s != INVALID_SOCKET && !G.wire[i].up_bytes && !G.wire[i].ended) FD_SET(G.wire[i].s, &in);
        if (!in.fd_count) Sleep(5);
        else if (select(0, &in, NULL, NULL, &wait) > 0)
            { peers_run(&in); for (i = 0; i < n; ++i) if (FD_ISSET(G.host[i].s, &in)) come_in(&G.host[i]); }
        peered_late(NULL, 0);
        while ((n = ll_recv(&kind, b, sizeof b)) >= 0) {
            if (kind == LV_PEERED) peered_late(b, n);
            else if (kind == LV_WIRED) wired(b, n);
            else if (kind == LV_FRIEND_IS) { friend_is(b, n); news = 1; }
        }
        if (news && G.changed && !s_stop) G.changed(1);
        for (i = 0; i < LV_WIRES; ++i) if (G.wire[i].s != INVALID_SOCKET) wire_run(&G.wire[i]);
        if (G.on) invites_run();
    }
    set_on(0);
    ll_close();
    return 0;
}

void l3_server(const char *server, char *full, int room)
{
    if (strchr(server, ':')) snprintf(full, room, "%s", server);
    else snprintf(full, room, "%s:%d", server, LV_PORT_360);
}

int l3_start(const char *server, void (*changed)(int))
{
    WSADATA w;
    int i;
    l3_stop();
    if (WSAStartup(MAKEWORD(2, 2), &w)) return 0;
    memset(&G, 0, sizeof G);
    for (i = 0; i < LV_WIRES; ++i) G.wire[i].s = INVALID_SOCKET;
    l3_server(server, G.server, sizeof G.server);
    G.changed = changed;
    s_stop = 0;
    s_thread = CreateThread(NULL, 0, wires_thread, NULL, 0, NULL);
    return s_thread != NULL;
}

void l3_stop(void)
{
    int i;
    if (!s_thread) return;
    s_stop = 1;
    WaitForSingleObject(s_thread, 8000);
    CloseHandle(s_thread);
    s_thread = NULL;
    LOCKED(for (i = 0; i < G.hosts; ++i) closesocket(G.host[i].s); for (i = 0; i < G.peers; ++i) closesocket(G.peer[i].s); G.hosts = G.peers = 0);
    WSACleanup();
}

int l3_wait(int ms)
{
    for (; ms > 0 && s_thread && !G.decided; ms -= 10) Sleep(10);
    if (G.on) Sleep(200);               /* (the friends come right behind it) */
    return G.on;
}

int l3_on(void) { return G.on; }
int l3_why(char *text, int room) { ll_explain(text, room); return ll_why(); }
uint64_t l3_xuid(void) { uint64_t x; LOCKED(x = G.xuid); return x; }
void l3_name(char *name, int room) { LOCKED(snprintf(name, room, "%s", G.name)); }
int l3_friends(L3Friend *to, int room)
{
    int n;
    LOCKED(n = min(room, G.friends); memcpy(to, G.friend_, n * sizeof *to));
    return n;
}

uint16_t l3_port(const char *host, uint16_t port)
{
    uint16_t here = 0;
    int i;
    if (!s_thread || !G.on) return 0;   /* (to be let in and thrown out at once is no "not there" for a game: it tries again without end) */
    AcquireSRWLockExclusive(&s_lock);
    for (i = 0; i < G.hosts && (G.host[i].port != port || strcmp(G.host[i].host, host)); ++i) {}
    if (i < G.hosts) here = G.host[i].here;
    else if (i < L3_HOSTS && strlen(host) < sizeof G.host[i].host) {
        Host *h = &G.host[i];
        struct sockaddr_in at;
        int size = sizeof at;
        u_long on = 1;
        h->s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        memset(&at, 0, sizeof at);
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (h->s != INVALID_SOCKET && !bind(h->s, (const struct sockaddr *)&at, sizeof at) && !listen(h->s, 8)
            && !getsockname(h->s, (struct sockaddr *)&at, &size)) {
            ioctlsocket(h->s, FIONBIO, &on);
            snprintf(h->host, sizeof h->host, "%s", host);
            h->port = port;
            here = h->here = ntohs(at.sin_port);
            ++G.hosts;
        } else if (h->s != INVALID_SOCKET) closesocket(h->s);
    }
    ReleaseSRWLockExclusive(&s_lock);
    return here;
}
