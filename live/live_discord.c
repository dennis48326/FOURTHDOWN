/* See live_discord.h. Tests: NFL_NET_BIND (net_link.c), NFL_DISCORD_TEST=http://127.0.0.1:<port> a stand-in for Discord,
 * NFL_DISCORD_BROWSER=<file> writes the address there instead of opening the browser. */
#define _CRT_RAND_S
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "live_game.h"
#include "live_discord.h"
#include "live_link.h"

#pragma comment(lib, "shell32.lib")

#define LD_BROWSER_TIME 300000          /* ms for the browser */

typedef struct {
    int job;                            /* LV_L_... */
    char server[256];
    volatile LONG stop;
} Job;
static SRWLOCK s_lock = SRWLOCK_INIT;   /* for these: */
static LdState s_state;
static int s_why;
static char s_name[16], s_url[1024];
static HANDLE s_thread;
static Job *s_job;

static void set(Job *j, LdState st, int why, const char *name)
{
    AcquireSRWLockExclusive(&s_lock);
    if (!j->stop) {
        s_state = st;
        s_why = why;
        if (name) snprintf(s_name, sizeof s_name, "%s", name);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

static void random_bytes(void *to, int n)
{
    uint8_t *p = to;
    unsigned v;
    while (n--) { rand_s(&v); *p++ = (uint8_t)(v >> 11); }
}

static void base64url(const uint8_t *b, int n, char *out)
{
    static const char d[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    int i;
    for (i = 0; i < n; i += 3) {
        const uint32_t v = (uint32_t)b[i] << 16 | (i + 1 < n ? b[i + 1] << 8 : 0) | (i + 2 < n ? b[i + 2] : 0);
        *out++ = d[v >> 18];
        *out++ = d[v >> 12 & 63];
        if (i + 1 < n) *out++ = d[v >> 6 & 63];
        if (i + 2 < n) *out++ = d[v & 63];
    }
    *out = 0;
}

/* ---- the server ---- */

typedef struct { SOCKET s; struct sockaddr_in to; LvCookie c; uint8_t nonce[16]; } Talk;

static void send_first(const Talk *t, int kind, const void *body, int bytes)
{
    uint8_t b[512];
    LvHead h;
    memset(&h, 0, sizeof h);
    h.magic = LV_MAGIC;
    h.kind = (uint8_t)kind;
    memcpy(b, &h, sizeof h);
    memcpy(b + sizeof h, body, bytes);
    sendto(t->s, (const char *)b, (int)sizeof h + bytes, 0, (const struct sockaddr *)&t->to, sizeof t->to);
}

/* Asks until there is an answer: LV_OK (the cookie, or `is`) or why not. */
static int ask(Job *j, Talk *t, int kind, const void *body, int bytes, LvLinked *is, int ms)
{
    const ULONGLONG since = GetTickCount64();
    ULONGLONG said = 0;
    int answered = 0;
    while (!j->stop) {
        WSAPOLLFD p;
        uint8_t b[512];
        struct sockaddr_in from;
        int room = sizeof from, n;
        LvHead h;
        const ULONGLONG now = GetTickCount64();
        if (now - since > (ULONGLONG)ms) return answered ? LV_NO_DISCORD : LV_NO_ANSWER;
        if (now - said > 700) { said = now; send_first(t, kind, body, bytes); }
        p.fd = t->s;
        p.events = POLLRDNORM;
        p.revents = 0;
        WSAPoll(&p, 1, 50);
        n = recvfrom(t->s, (char *)b, sizeof b, 0, (struct sockaddr *)&from, &room) - (int)sizeof h;
        if (n < 0 || from.sin_addr.s_addr != t->to.sin_addr.s_addr || from.sin_port != t->to.sin_port) continue;
        memcpy(&h, b, sizeof h);
        if (h.magic != LV_MAGIC) continue;
        if (h.kind == LV_COOKIE && kind == LV_HELLO && n == sizeof t->c) { memcpy(&t->c, b + sizeof h, sizeof t->c); return LV_OK; }
        if (h.kind == LV_REFUSED && n == sizeof(LvRefused) && !memcmp(b + sizeof h, t->nonce, 16)) return ((const LvRefused *)(b + sizeof h))->why;
        if (h.kind == LV_LINKED && kind == LV_LINK && n == sizeof *is && !memcmp(b + sizeof h, t->nonce, 16)) {
            memcpy(is, b + sizeof h, sizeof *is);
            is->name[15] = 0;
            answered = 1;
            if (is->why != LV_WAIT) return is->why;
        }
    }
    return LD_W_CANCELLED;
}

static int hello(Job *j, Talk *t)       /* a fresh cookie, for one question */
{
    LvHello q;
    memset(&q, 0, sizeof q);
    q.version = LV_VERSION;
    random_bytes(t->nonce, 16);
    memcpy(q.nonce, t->nonce, 16);
    return ask(j, t, LV_HELLO, &q, sizeof q, NULL, 6000);
}

static void link_is(const Talk *t, const uint8_t verifier[32], int what, LvLink *q)
{
    memset(q, 0, sizeof *q);
    q->version = LV_VERSION;
    memcpy(q->nonce, t->nonce, 16);
    memcpy(q->cookie, t->c.cookie, 16);
    q->what = (uint8_t)what;
    lv_who(verifier, q->who);
    lv_prove(verifier, q->nonce, q->cookie, 1, q->proof);
}

/* ---- the browser ---- */

static int from_hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* A value out of "GET /discord?a=b&c=d HTTP/1.1"; only letters that Discord's answers have. */
static int query(const char *line, const char *name, char *out, int room)
{
    const size_t n = strlen(name);
    const char *p = strchr(line, '?');
    int k = 0;
    out[0] = 0;
    while (p && *++p) {
        if (!strncmp(p, name, n) && p[n] == '=') {
            for (p += n + 1; *p && *p != '&' && *p != ' ' && k < room - 1; ++p) {
                char c = *p;
                if (c == '%' && from_hex(p[1]) >= 0 && from_hex(p[2]) >= 0) { c = (char)(from_hex(p[1]) * 16 + from_hex(p[2])); p += 2; }
                if (c <= ' ' || c > 126) return 0;
                out[k++] = c;
            }
            out[k] = 0;
            return k > 0 && (!*p || *p == '&' || *p == ' ');
        }
        p = strpbrk(p, "& ");
        if (p && *p == ' ') break;
    }
    return 0;
}

static void page(SOCKET s, const char *status, const char *head, const char *text)
{
    char body[1200], all[1600];
    snprintf(body, sizeof body,
             "<!doctype html><meta charset=utf-8><title>FOURTHDOWN</title><style>body{background:#0c1118;color:#e8edf2;font:18px 'Segoe UI',sans-serif;"
             "display:grid;place-content:center;height:100vh;margin:0;text-align:center}h1{color:#e0b040;font-size:30px}</style><h1>%s</h1><p>%s</p>", head, text);
    snprintf(all, sizeof all, "HTTP/1.1 %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %d\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n\r\n%s",
             status, (int)strlen(body), body);
    send(s, all, (int)strlen(all), 0);
}

static void open_browser(void)
{
    const char *e = live_env("DISCORD_BROWSER");
    char url[sizeof s_url];
    AcquireSRWLockShared(&s_lock);
    memcpy(url, s_url, sizeof url);
    ReleaseSRWLockShared(&s_lock);
    if (!url[0]) return;
    if (e && *e) {
        FILE *f = fopen(e, "w");
        if (f) { fputs(url, f); fclose(f); }
    } else ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
}

/* Listens on this PC for the browser that comes back from Discord. */
static int browser(Job *j, uint64_t app, const char *verifier, char code[160])
{
    struct sockaddr_in at;
    uint8_t hash[32], r[24];
    char challenge[48], state[40];
    const char *base = live_env("DISCORD_TEST");
    BOOL alone = TRUE;
    const ULONGLONG since = GetTickCount64();
    const SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int why = LD_W_TIME;
    memset(&at, 0, sizeof at);
    at.sin_family = AF_INET;
    at.sin_port = htons(LV_DISCORD_PORT);
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(l, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&alone, sizeof alone);
    if (l == INVALID_SOCKET || bind(l, (const struct sockaddr *)&at, sizeof at) || listen(l, 8)) {
        if (l != INVALID_SOCKET) closesocket(l);
        return LD_W_PORT;
    }
    lv_sha256(verifier, strlen(verifier), hash);
    base64url(hash, 32, challenge);
    random_bytes(r, sizeof r);
    base64url(r, sizeof r, state);
    if (!base || strncmp(base, "http://127.0.0.1:", 17)) base = "https://discord.com";
    AcquireSRWLockExclusive(&s_lock);
    snprintf(s_url, sizeof s_url,
             "%s/oauth2/authorize?response_type=code&client_id=%llu&scope=identify&redirect_uri=http%%3A%%2F%%2F127.0.0.1%%3A32101%%2Fdiscord"
             "&state=%s&code_challenge=%s&code_challenge_method=S256", base, (unsigned long long)app, state, challenge);
    ReleaseSRWLockExclusive(&s_lock);
    open_browser();
    while (!j->stop && GetTickCount64() - since < LD_BROWSER_TIME) {
        WSAPOLLFD p;
        SOCKET c;
        char b[4096], back[64], error[64], iss[64];
        int n = 0, k;
        DWORD wait = 2000;
        p.fd = l;
        p.events = POLLRDNORM;
        p.revents = 0;
        if (WSAPoll(&p, 1, 100) <= 0) continue;
        c = accept(l, NULL, NULL);
        if (c == INVALID_SOCKET) continue;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char *)&wait, sizeof wait);
        while (n < (int)sizeof b - 1 && (k = recv(c, b + n, (int)sizeof b - 1 - n, 0)) > 0) {
            n += k;
            b[n] = 0;
            if (strstr(b, "\r\n\r\n")) break;
        }
        b[n] = 0;
        strtok(b, "\r\n");
        if (strncmp(b, "GET /discord?", 13)) page(c, "404 Not Found", "FOURTHDOWN", "Nothing here.");
        else if (!query(b, "state", back, sizeof back) || strcmp(back, state)) page(c, "400 Bad Request", "Not this one", "This page belongs to an earlier try. Start again in the launcher.");
        else if (base[4] == 's' && query(b, "iss", iss, sizeof iss) && strcmp(iss, "https://discord.com")) page(c, "400 Bad Request", "Not this one", "This does not come from Discord.");
        else if (query(b, "error", error, sizeof error)) {
            page(c, "200 OK", "Not signed in", "You can close this page and go back to the launcher.");
            why = LD_W_DECLINED;
        } else if (query(b, "code", code, 160)) {
            page(c, "200 OK", "Thank you", "You can close this page and go back to the launcher.");
            why = LV_OK;
        } else page(c, "400 Bad Request", "Something is missing", "Start again in the launcher.");
        shutdown(c, SD_SEND);
        while (recv(c, b, sizeof b, 0) > 0) {}
        closesocket(c);
        if (why != LD_W_TIME) break;
    }
    closesocket(l);
    AcquireSRWLockExclusive(&s_lock);
    s_url[0] = 0;
    ReleaseSRWLockExclusive(&s_lock);
    return j->stop ? LD_W_CANCELLED : why;
}

/* ---- one job ---- */

static void run(Job *j, Talk *t)
{
    uint8_t secret[32], verifier[32], server[16];
    uint64_t app;
    LvLink q;
    LvLinked is;
    int why;
    if (!ll_secret(secret)) { set(j, LD_FAILED, LV_NO_ACCOUNT, NULL); return; }
    if (!ll_find(j->server, &t->to)) { set(j, LD_FAILED, LV_NO_ADDRESS, NULL); return; }
    why = hello(j, t);
    if (why) { set(j, LD_FAILED, why, NULL); return; }
    if (!t->c.discord) { set(j, LD_NAMES, LV_OK, NULL); return; }
    app = t->c.discord;
    memcpy(server, t->c.server, 16);
    lv_verifier(secret, server, verifier);
    if (j->job != LV_L_LINK) {
        link_is(t, verifier, j->job, &q);
        why = ask(j, t, LV_LINK, &q, sizeof q, &is, 6000);
    } else {
        uint8_t seed[32];
        char code[160] = "", host[64] = "", secret_of_code[65];
        int i;
        for (i = 0; i < 63 && j->server[i] && j->server[i] != ':'; ++i) host[i] = j->server[i] >= 'A' && j->server[i] <= 'Z' ? j->server[i] + 32 : j->server[i];
        random_bytes(seed, 32);
        lv_code_verifier(seed, verifier, server, host, secret_of_code);
        set(j, LD_BROWSER, LV_OK, NULL);
        why = browser(j, app, secret_of_code, code);
        if (!why) {
            set(j, LD_LINKING, LV_OK, NULL);
            why = hello(j, t);          /* (the first cookie is too old by now) */
        }
        if (!why && memcmp(server, t->c.server, 16)) why = LV_NO_ANSWER;
        if (!why) {
            link_is(t, verifier, LV_L_LINK, &q);
            memcpy(q.verifier, verifier, 32);
            memcpy(q.seed, seed, 32);
            memcpy(q.host, host, 64);
            memcpy(q.code, code, 160);
            why = ask(j, t, LV_LINK, &q, sizeof q, &is, 40000);
        }
    }
    if (!why) set(j, LD_LINKED, LV_OK, is.name);
    else if (j->job != LV_L_LINK && why != LV_NEEDS_DISCORD) set(j, LD_FAILED, why, NULL);
    else set(j, LD_UNLINKED, why == LV_NEEDS_DISCORD || why == LD_W_CANCELLED ? LV_OK : why, NULL);
    fprintf(stderr, "[LIVE] Discord: job %d, %d\n", j->job, why);
}

static DWORD WINAPI job_thread(LPVOID a)
{
    Job *j = a;
    WSADATA w;
    Talk t;
    struct sockaddr_in at;
    const char *e = live_env("NET_BIND");
    u_long on = 1;
    DWORD off = 0, ret;
    memset(&t, 0, sizeof t);
    if (!WSAStartup(MAKEWORD(2, 2), &w)) {
        t.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        memset(&at, 0, sizeof at);
        at.sin_family = AF_INET;
        if (e && *e) inet_pton(AF_INET, e, &at.sin_addr);
        if (t.s != INVALID_SOCKET && !bind(t.s, (const struct sockaddr *)&at, sizeof at)) {
            ioctlsocket(t.s, FIONBIO, &on);
            WSAIoctl(t.s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &ret, NULL, NULL);
            run(j, &t);
        } else set(j, LD_FAILED, LV_NO_ANSWER, NULL);
        if (t.s != INVALID_SOCKET) closesocket(t.s);
        WSACleanup();
    }
    return 0;
}

void ld_stop(void)
{
    HANDLE t;
    Job *j;
    AcquireSRWLockExclusive(&s_lock);
    t = s_thread;
    j = s_job;
    s_thread = NULL;
    s_job = NULL;
    if (j) j->stop = 1;
    s_state = LD_IDLE;
    s_why = LV_OK;
    ReleaseSRWLockExclusive(&s_lock);
    if (!t) return;
    /* It ends by itself; when it is looking an address up that may take a while, and it touches nothing any more. */
    if (WaitForSingleObject(t, 3000) == WAIT_OBJECT_0) free(j);
    CloseHandle(t);
}

static void begin(const char *server, int job)
{
    Job *j;
    ld_stop();
    j = calloc(1, sizeof *j);
    if (!j) return;
    j->job = job;
    snprintf(j->server, sizeof j->server, "%s", server);
    AcquireSRWLockExclusive(&s_lock);
    s_state = LD_ASKING;
    s_job = j;
    s_thread = CreateThread(NULL, 0, job_thread, j, 0, NULL);
    ReleaseSRWLockExclusive(&s_lock);
}
void ld_ask(const char *server) { begin(server, LV_L_ASK); }
void ld_link(const char *server) { begin(server, LV_L_LINK); }
void ld_unlink(const char *server) { begin(server, LV_L_UNLINK); }
void ld_open_browser(void) { open_browser(); }

LdState ld_state(void) { return s_state; }
void ld_name(char *name, int room)
{
    AcquireSRWLockShared(&s_lock);
    snprintf(name, room, "%s", s_name);
    ReleaseSRWLockShared(&s_lock);
}

void ld_explain(char *text, int room)
{
    switch (s_why) {
    case LV_OK: case LD_W_CANCELLED: text[0] = 0; break;
    case LD_W_DECLINED: snprintf(text, room, "The sign-in was cancelled on Discord's page."); break;
    case LD_W_PORT: snprintf(text, room, "Another program on this PC uses TCP port %d. Is a second launcher open?", LV_DISCORD_PORT); break;
    case LD_W_TIME: snprintf(text, room, "Discord's page was not answered in time."); break;
    case LV_NO_DISCORD: snprintf(text, room, "Discord did not confirm the sign-in. Try again."); break;
    case LV_WRONG_ADDRESS: snprintf(text, room, "The server does not accept this address for the Discord sign-in."); break;
    case LV_LATER: snprintf(text, room, "The server takes no more sign-ins from here for now. Try again later."); break;
    case LV_BANNED: snprintf(text, room, "This account may not play on this server."); break;
    case LV_NO_ANSWER: snprintf(text, room, "The server does not answer. It may be down."); break;
    case LV_NO_ADDRESS: snprintf(text, room, "The server was not found. Is this PC online?"); break;
    default: ll_explain_why(s_why, text, room);
    }
}
