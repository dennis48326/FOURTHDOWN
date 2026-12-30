/* See live_link.h. Tests: NFL_NET_BIND, NFL_NET_LOSS (net_link.c), NFL_LIVE_KEY=<file> another player's secret. */
#define _CRT_RAND_S
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "live_game.h"
#include "live_link.h"

#define LL_QUEUE 256
#define LL_ANSWER 8000                  /* ms to sign in */
#define LL_SILENCE 25000                /* ms without a word: lost */

typedef struct { int kind, bytes; uint8_t body[LV_PEER_ROOM]; } Got;

static struct {
    SOCKET s;
    LlState state;
    int why;
    struct sockaddr_in to;
    char address[256], name[16], server[24];
    void (*play)(uint32_t play[3]);
    uint32_t title;
    uint8_t secret[32], nonce[16], verifier[32], key[32];
    LvLogin login;
    int step, is_new;                   /* 0 HELLO, 1 LOGIN */
    ULONGLONG since, said;
    uint64_t xuid;
    LvPipe pipe;
    Got q[LL_QUEUE];
    unsigned in, out;
    int loss;
} L;
static SRWLOCK s_lock = SRWLOCK_INIT;
static HANDLE s_thread;
static volatile LONG s_stop;
#define LOCKED(what) do { AcquireSRWLockExclusive(&s_lock); what; ReleaseSRWLockExclusive(&s_lock); } while (0)

static void random_bytes(void *to, int n)
{
    uint8_t *p = to;
    unsigned v;
    while (n--) { rand_s(&v); *p++ = (uint8_t)(v >> 11); }
}

static void put(void *unused, const void *data, int bytes)
{
    unsigned r;
    (void)unused;
    if (L.loss && !rand_s(&r) && (int)(r % 1000) < L.loss) return;
    sendto(L.s, data, bytes, 0, (const struct sockaddr *)&L.to, sizeof L.to);
}

static void put_first(int kind, const void *body, int bytes)       /* before there is a pipe */
{
    uint8_t b[512];
    LvHead h;
    memset(&h, 0, sizeof h);
    h.magic = LV_MAGIC;
    h.kind = (uint8_t)kind;
    if (kind == LV_LOGIN) h.id = L.title;
    memcpy(b, &h, sizeof h);
    memcpy(b + sizeof h, body, bytes);
    put(NULL, b, (int)sizeof h + bytes);
}

static void failed(int why)
{
    if (L.state == LL_FAILED) return;
    L.state = LL_FAILED;
    L.why = why;
    fprintf(stderr, "[LIVE] not signed in: %d\n", why);
}

/* The player's secret: 32 random bytes in the game's key file (live_game.h), next to the program. Who has it is this player. */
int ll_secret(uint8_t secret[32])
{
    char path[MAX_PATH + 32], text[80] = "", *slash;
    const char *e = live_env("LIVE_KEY");
    FILE *f;
    int i;
    if (e && *e) snprintf(path, sizeof path, "%s", e);
    else {
        GetModuleFileNameA(NULL, path, MAX_PATH);
        slash = strrchr(path, '\\');
        strcpy(slash ? slash + 1 : path, live_game.key_file);
    }
    f = fopen(path, "r");
    if (f) {
        const char *line = fgets(text, sizeof text, f);
        fclose(f);
        for (i = 0; line && i < 32; ++i) {
            unsigned v;
            if (sscanf(text + 2 * i, "%2x", &v) != 1) break;
            secret[i] = (uint8_t)v;
        }
        if (i == 32) return 1;
        fprintf(stderr, "[LIVE] %s is damaged\n", path);
        return 0;                       /* (not written over: it may be a player's only one) */
    }
    if (errno != ENOENT) return 0;
    random_bytes(secret, 32);
    f = fopen(path, "wx");
    if (!f) return 0;
    for (i = 0; i < 32; ++i) fprintf(f, "%02x", secret[i]);
    fprintf(f, "\nYour key for playing online: whoever has it is you on the server. Keep a copy, give it to nobody.\n");
    return !fclose(f);
}

static void say_login(void)
{
    LvLogin *l = &L.login;
    lv_prove(L.verifier, l->nonce, l->cookie, 1, l->proof);
    lv_prove(L.verifier, l->nonce, l->cookie, 0, L.key);
    l->is_new = (uint8_t)L.is_new;
    if (L.is_new) memcpy(l->verifier, L.verifier, 32);
    put_first(LV_LOGIN, l, sizeof *l);
}

static void take_first(const uint8_t *b, int bytes)
{
    LvHead h;
    const uint8_t *body = b + sizeof h;
    const int n = bytes - (int)sizeof h;
    if (n < 0) return;
    memcpy(&h, b, sizeof h);
    if (h.magic != LV_MAGIC) return;
    if (h.kind == LV_COOKIE && n == sizeof(LvCookie) && L.step == 0) {
        LvCookie c;
        memcpy(&c, body, sizeof c);
        memcpy(L.login.cookie, c.cookie, 16);
        lv_verifier(L.secret, c.server, L.verifier);
        lv_who(L.verifier, L.login.who);
        L.step = 1;
        L.said = 0;
    } else if (h.kind == LV_REFUSED && n == sizeof(LvRefused)) {
        LvRefused r;
        memcpy(&r, body, sizeof r);
        if (memcmp(r.nonce, L.nonce, 16)) return;
        if (r.why == LV_NO_ACCOUNT && L.step == 1 && !L.is_new) { L.is_new = 1; L.said = 0; return; }
        if (r.why == LV_NO_ACCOUNT) return;             /* (to the login before) */
        failed(r.why);
    } else if (h.kind == LV_WELCOME && L.step == 1) {
        LvWelcome w;
        int kind, size, fresh;
        const uint8_t *in;
        if (n != sizeof w + LV_MAC) return;
        lv_pipe_open(&L.pipe, h.id, L.key, 0, GetTickCount64());
        if (lv_pipe_take(&L.pipe, b, bytes, GetTickCount64(), &kind, &in, &size, &fresh) != 1) return;     /* not the server's */
        memcpy(&w, body, sizeof w);
        if (w.id != h.id || memcmp(w.nonce, L.nonce, 16)) return;
        L.xuid = w.xuid;
        memcpy(L.server, w.server, sizeof L.server);
        L.server[sizeof L.server - 1] = 0;
        w.name[sizeof w.name - 1] = 0;
        if (w.name[0]) memcpy(L.name, w.name, sizeof L.name);
        L.pipe.owe = 1;
        L.state = LL_ON;
        L.why = LV_OK;
        fprintf(stderr, "[LIVE] signed in to %s as %s, %u online\n", L.server, L.name, w.players);
    }
}

static void take(const uint8_t *b, int bytes)
{
    int kind, size, fresh, what;
    const uint8_t *body;
    if (L.in - L.out >= LL_QUEUE) return;               /* the game does not listen now: they are sent again */
    what = lv_pipe_take(&L.pipe, b, bytes, GetTickCount64(), &kind, &body, &size, &fresh);
    if (what == 3) { failed(LV_LOST); return; }
    if (what != 2 && what != 4) return;
    if (kind == LV_KICK) { failed(size ? body[0] : LV_LOST); return; }
    L.q[L.in % LL_QUEUE].kind = kind;
    L.q[L.in % LL_QUEUE].bytes = size;
    memcpy(L.q[L.in++ % LL_QUEUE].body, body, size);
}

static void pump(void)
{
    const ULONGLONG t = GetTickCount64();
    int n;
    for (n = 0; n < 200 && (L.state == LL_CALLING || L.state == LL_ON); ++n) {
        uint8_t b[2048];
        struct sockaddr_in from;
        int room = sizeof from;
        const int bytes = recvfrom(L.s, (char *)b, sizeof b, 0, (struct sockaddr *)&from, &room);
        if (bytes == SOCKET_ERROR) { if (WSAGetLastError() == WSAEMSGSIZE) continue; break; }
        if (from.sin_addr.s_addr != L.to.sin_addr.s_addr || from.sin_port != L.to.sin_port) continue;
        if (L.state == LL_CALLING) take_first(b, bytes);
        else take(b, bytes);
    }
    if (L.state == LL_CALLING) {
        if (t - L.since > LL_ANSWER) { failed(LV_NO_ANSWER); return; }
        if (t - L.said < 400) return;
        L.said = t;
        if (L.step == 0) {
            LvHello q;
            memset(&q, 0, sizeof q);
            q.version = LV_VERSION;
            memcpy(q.nonce, L.nonce, 16);
            put_first(LV_HELLO, &q, sizeof q);
        } else say_login();
    } else if (L.state == LL_ON) {
        lv_pipe_run(&L.pipe, t, 5000, put, NULL);
        if (GetTickCount64() - L.pipe.heard > LL_SILENCE) failed(LV_LOST);      /* (not t: what came just now was heard after it) */
    }
}

int ll_find(const char *server, struct sockaddr_in *at)
{
    char name[256], number[16];
    struct addrinfo hint, *r = NULL;
    char *colon;
    snprintf(name, sizeof name, "%s", server);
    snprintf(number, sizeof number, "%d", LV_PORT);
    colon = strrchr(name, ':');
    if (colon) { *colon = 0; snprintf(number, sizeof number, "%s", colon + 1); }
    memset(&hint, 0, sizeof hint);
    hint.ai_family = AF_INET;
    hint.ai_socktype = SOCK_DGRAM;
    if (!name[0] || atoi(number) < 1 || atoi(number) > 65535 || getaddrinfo(name, number, &hint, &r) || !r) return 0;
    memcpy(at, r->ai_addr, sizeof *at);
    freeaddrinfo(r);
    return 1;
}

static DWORD WINAPI link_thread(LPVOID unused)
{
    uint32_t play[3] = {0, 0, 0};
    int why = LV_OK;
    (void)unused;
    L.play(play);                       /* (nobody else looks at these until the state says so) */
    memcpy(L.login.play, play, sizeof play);
    if (!ll_secret(L.secret)) why = LV_NO_ACCOUNT;
    else if (!ll_find(L.address, &L.to)) why = LV_NO_ADDRESS;
    LOCKED(L.since = GetTickCount64(); if (why) failed(why));
    while (!s_stop && !why) {
        WSAPOLLFD p;
        p.fd = L.s;
        p.events = POLLRDNORM;
        p.revents = 0;
        WSAPoll(&p, 1, 10);
        LOCKED(pump());
    }
    return 0;
}

int ll_open(const char *server, uint32_t title, const char *name, void (*play)(uint32_t play[3]))
{
    WSADATA w;
    struct sockaddr_in at;
    u_long on = 1;
    DWORD off = 0, ret;
    const char *e;
    ll_close();
    memset(&L, 0, sizeof L);
    if (WSAStartup(MAKEWORD(2, 2), &w)) return 0;
    L.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    memset(&at, 0, sizeof at);
    at.sin_family = AF_INET;
    e = live_env("NET_BIND");
    if (e && *e) inet_pton(AF_INET, e, &at.sin_addr);
    if (L.s == INVALID_SOCKET || bind(L.s, (const struct sockaddr *)&at, sizeof at)) {
        if (L.s != INVALID_SOCKET) closesocket(L.s);
        WSACleanup();
        return 0;
    }
    ioctlsocket(L.s, FIONBIO, &on);
    WSAIoctl(L.s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &ret, NULL, NULL);    /* SIO_UDP_CONNRESET */
    e = live_env("NET_LOSS");
    if (e) L.loss = (int)(atof(e) * 10);
    snprintf(L.address, sizeof L.address, "%s", server);
    snprintf(L.name, sizeof L.name, "%s", name);
    L.play = play;
    L.title = title;
    random_bytes(L.nonce, 16);
    L.login.version = LV_VERSION;
    memcpy(L.login.nonce, L.nonce, 16);
    memcpy(L.login.name, L.name, sizeof L.login.name);
    L.state = LL_CALLING;
    L.since = GetTickCount64();
    s_stop = 0;
    s_thread = CreateThread(NULL, 0, link_thread, NULL, 0, NULL);
    return 1;
}

void ll_close(void)
{
    HANDLE t = NULL;
    AcquireSRWLockExclusive(&s_lock);
    if (L.state != LL_OFF) {
        if (L.state == LL_ON) lv_pipe_bye(&L.pipe, put, NULL);
        L.state = LL_OFF;
        s_stop = 1;
        t = s_thread;
        s_thread = NULL;
    }
    ReleaseSRWLockExclusive(&s_lock);
    if (!t) return;
    WaitForSingleObject(t, 5000);       /* (it may be looking the address up) */
    CloseHandle(t);
    closesocket(L.s);
    WSACleanup();
}

LlState ll_state(void) { return L.state; }
int ll_why(void) { return L.why; }
uint32_t ll_id(void) { return L.pipe.id; }
uint64_t ll_xuid(void) { return L.xuid; }
int ll_ping(void) { return L.pipe.ping; }
void ll_server(char *name, int room) { LOCKED(snprintf(name, room, "%s", L.server)); }
void ll_name(char *name, int room) { LOCKED(snprintf(name, room, "%s", L.name)); }
int ll_place(LvPlace *at)
{
    at->ip = L.to.sin_addr.s_addr;
    at->port = L.to.sin_port;
    return L.state == LL_ON;
}

int ll_send(int kind, const void *body, int bytes)
{
    int ok;
    LOCKED(ok = L.state == LL_ON && lv_pipe_put(&L.pipe, kind, body, bytes));
    return ok;
}

int ll_send_loose(int kind, const void *body, int bytes)
{
    uint8_t b[sizeof(LvHead) + LV_PEER_ROOM + LV_MAC];
    int ok;
    if (bytes > LV_PEER_ROOM) return 0;
    LOCKED(ok = L.state == LL_ON; if (ok) put(NULL, b, lv_seal(&L.pipe, b, kind, 0, body, bytes)));
    return ok;
}

int ll_recv(int *kind, void *body, int room)
{
    int n = -1;
    AcquireSRWLockExclusive(&s_lock);
    if (L.in != L.out) {
        const Got *g = &L.q[L.out++ % LL_QUEUE];
        *kind = g->kind;
        n = min(g->bytes, room);
        memcpy(body, g->body, n);
    }
    ReleaseSRWLockExclusive(&s_lock);
    return n;
}

void ll_explain(char *text, int room) { ll_explain_why(L.why, text, room); }
void ll_explain_why(int why, char *text, int room)
{
    switch (why) {
    case LV_NO_ANSWER: snprintf(text, room, "The server does not answer. It may be down; try again later."); break;
    case LV_NO_ADDRESS: snprintf(text, room, "The server was not found (%s). Is this PC connected to the internet?", L.address); break;
    case LV_OTHER_VERSION: snprintf(text, room, "The server is of another version than this port."); break;
    case LV_NAME_TAKEN: snprintf(text, room, "The name %s belongs to somebody else on this server. Choose another one on the launcher's ONLINE page.", L.name); break;
    case LV_BAD_NAME:
        if (!L.name[0]) { snprintf(text, room, "The server has its Discord sign-in switched off, so nobody can sign in. Try again later."); break; }
        snprintf(text, room, "The server does not take the name %s. Choose another one on the launcher's ONLINE page.", L.name); break;
    case LV_NO_ACCOUNT: snprintf(text, room, "%s, your key for playing online, cannot be read or written.", live_game.key_file); break;
    case LV_CLOSED: snprintf(text, room, "This server takes no new players."); break;
    case LV_FULL: snprintf(text, room, "The server is full."); break;
    case LV_BANNED: snprintf(text, room, "The name %s may not play on this server.", L.name); break;
    case LV_ELSEWHERE: snprintf(text, room, "%s has signed in on another PC.", L.name); break;
    case LV_LATER: snprintf(text, room, "The server takes no more new names from here for now. Try again later."); break;
    case LV_NEEDS_DISCORD: snprintf(text, room, "This server needs your Discord sign-in, once. Press Escape for the launcher and use the Discord button on its ONLINE page."); break;
    case LV_OTHER_GAME: snprintf(text, room, "This server is not for this game."); break;
    case LV_LOST: snprintf(text, room, "The connection to the server was lost."); break;
    default: text[0] = 0;
    }
}
