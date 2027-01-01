/* Xbox Live's functions, answered by a server of ours (server/README.md) in place of Microsoft's: what is the same in every
 * game. The library (XONLINE, XNET) was linked into each game, so its functions have other addresses in each; a game's own
 * module (NFL 2K5: src/live.inc) says which is which, one line each, and does what only that game does. How to: README.md.
 * While a server is named (the launcher's ONLINE page, or, with the game's own letters in front as in live_game.h,
 *   NFL_LIVE=<address[:port]>     the server
 *   NFL_NET_NAME=<name>           the player's name there
 * ) they are the ones in here; without one they stay the game's own. live_link.c talks to the server. Once two players have
 * agreed on a match, both copies find each other with the server's help (lv_meet).
 *
 * The library's way: a call that takes time gives back a task, which the game asks every frame whether it is done
 * (XOnlineTaskContinue: 0 not yet, below 0 it went wrong, else done) and closes (XOnlineTaskClose). Arguments are all on the stack.
 * The functions have Microsoft's names as far as they are known (from what they do; the library itself has none).
 *
 * This file is included by the module, in the file that has the game's memory at hand: MEM8/16/32, XBOX_PTR, g_eax, g_esp,
 * RET(arguments), xbox_HeapAlloc. The module defines before it:
 *   live_log(format, ...)         a line in the log
 *   LIVE_SEARCH_IDS               {..}: which attribute of a match each filter of the game's search is about, in their order
 *   LIVE_SEARCH_SESSION           the number of its search for one certain match
 *   LIVE_LETTER_PORT              the port its challenges come from, as far as it knows
 * and anywhere the functions named live_game_... below. */
#include "live_game.h"
#include "live_link.h"
#include "net_link.h"

static void live_game_play(uint32_t play[3]);       /* what two copies need to have in common to play (in live_link.c's thread) */
static int live_game_playing(void);                 /* a match is on: it goes on without the server */
static void live_game_named(const char *name);      /* signed in: the name the server has for us */
static void live_game_news(void);                   /* the latest news are here (s_lv.paper; lv_paper) */
static void live_game_records(void);                /* (NFL_LIVE_TRACE: what the records of a match are made of) */

/* The module's table: its function `at`, which has the generated one as at_gen, is one of those in here; begins a task that ends as
 * said, given back where argument `to` says; or only gives a value. args: how many the function has. */
#define LIVE_FUNCTION(at, name) void at(void) { if (live_on()) lv_##name(); else at##_gen(); }
#define LIVE_TASK(at, kind, result, to, args) void at(void) { if (!live_on()) { at##_gen(); return; } lv_begin(kind, result, LV_ARG(to)); LV_DONE(0, args); }
#define LIVE_GIVES(at, value, args) void at(void) { if (!live_on()) { at##_gen(); return; } LV_DONE(value, args); }

#define LV_SAY_WRONG 0x80151FFFu        /* an error of ours: its words are ll_explain's (the module shows them) */
#define LV_E_FAIL    0x80004005u
#define LV_ADDRESS(id) (0x0Au | (id) << 8)      /* another player's address, as far as the game knows: 10.x.x.x */
#define LV_ARG(n)    MEM32(g_esp + 4 + 4 * (n))
#define LV_DONE(value, n) do { g_eax = (uint32_t)(value); RET(n); } while (0)

enum { LT_FREE, LT_DONE, LT_LOGON, LT_USERS, LT_SESSION, LT_SEARCH, LT_START, LT_FRIENDS, LT_READ, LT_ADD, LT_BOARD };
enum { LM_FOUND = 0x200, LM_POINTERS = 0xA80, LM_PROBE = 0xB00, LM_PROBE_OWN = 0xD80, LM_TEXT = 0xE00, LM_USERS = 0x1400, LM_BYTES = 0x1780 };      /* (8 users: NHL 2K5 looks at as many) */
#define LV_FOUND_BYTES 0x54u
#define LV_TOLDS 32
typedef struct { int kind, left; uint32_t result, req, specs, count; } LvTask;
typedef struct { LvFound f; uint8_t body[LV_BODY]; int bytes; } LvHit;
typedef struct { uint32_t from; int bytes; uint8_t body[1100]; } LvLetter;

static struct {
    int read;
    char server[256], name[16];
    uint32_t mem;                       /* the game sees its answers here */
    LvTask task[32];
    LvSessionIs session;
    uint8_t open[4];
    LvHit hit[25];
    int hits;
    LvFriendIs friends[100];
    int friend_count, friends_new, friends_end;
    uint32_t news;                      /* a bit for each kind of notification */
    LvLetter told[LV_TOLDS];
    unsigned told_in, told_out;
    LvMatchKey key;
    int have_key;
    int nameless;                       /* no name yet: only a Discord account will do */
    uint32_t with;                      /* whom we are to meet, */
    ULONGLONG until;                    /* and until when we try */
    char paper[LV_NEWS_ROOM + 1];       /* the server's latest news */
    int paper_bytes, paper_part;
    uint32_t next_req;
} s_lv;

/* Is there a server instead of Xbox Live? */
static int live_on(void)
{
    if (!s_lv.read) {
        const char *server = live_env("LIVE"), *name = live_env("NET_NAME");
        s_lv.read = 1;
        if (server && *server && nl_state() == NL_CLOSED && !live_env("NET")) {      /* (else: a match opened in the launcher) */
            int i, n = 0;
            snprintf(s_lv.server, sizeof s_lv.server, "%s", server);
            for (i = 0; name && name[i] && n < 15; ++i) if (name[i] > 32 && name[i] < 127) s_lv.name[n++] = name[i];
            if (!n) { strcpy(s_lv.name, "Player"); s_lv.nameless = live_game.discord_only; }
        }
    }
    return s_lv.server[0] != 0;
}

static uint32_t lv_mem(void)
{
    if (!s_lv.mem) {
        s_lv.mem = xbox_HeapAlloc(LM_BYTES, 16);
        memset((void *)XBOX_PTR(s_lv.mem), 0, LM_BYTES);
    }
    return s_lv.mem;
}

static uint32_t lv_text(const char *text)
{
    const uint32_t at = lv_mem() + LM_TEXT;
    int i;
    for (i = 0; i < 511 && text[i]; ++i) MEM16(at + 2 * i) = (uint8_t)text[i];
    MEM16(at + 2 * i) = 0;
    return at;
}

/* ---- tasks ---- */

static LvTask *lv_task(uint32_t handle)
{
    const uint32_t i = handle - 0x7A000001u;
    return i < 32 && s_lv.task[i].kind ? &s_lv.task[i] : NULL;
}
static LvTask *lv_begin(int kind, uint32_t result, uint32_t to)
{
    static LvTask none;
    uint32_t i;
    for (i = 0; i < 32 && s_lv.task[i].kind; ++i) {}
    if (to) MEM32(to) = i < 32 ? 0x7A000001u + i : 0;
    if (i == 32) { live_log("no task left\n"); memset(&none, 0, sizeof none); return &none; }
    memset(&s_lv.task[i], 0, sizeof s_lv.task[i]);
    s_lv.task[i].kind = kind;
    s_lv.task[i].result = result;
    s_lv.task[i].req = ++s_lv.next_req;
    return &s_lv.task[i];
}
static LvTask *lv_waiting(int kind, uint32_t req)       /* req 0 = any */
{
    int i;
    for (i = 0; i < 32; ++i)
        if (s_lv.task[i].kind == kind && !s_lv.task[i].result && (!req || s_lv.task[i].req == req)) return &s_lv.task[i];
    return NULL;
}

static void lv_stats_are(const uint8_t *body, int bytes);
static void lv_board_is(const uint8_t *body, int bytes);

/* The latest news as a page of the game's: UTF-16 with \r\n after every line, lines no longer than width (in hundredths of the letters'
 * size), since these pages do not break long ones. How many letters. */
static int lv_paper(uint32_t at, int room, int most_lines, int width)
{
    static const uint8_t wide[95] = {   /* the page's lettering is Arial */
        28, 28, 36, 56, 56, 89, 67, 19, 33, 33, 39, 58, 28, 33, 28, 28, 56, 56, 56, 56, 56, 56, 56, 56,
        56, 56, 28, 28, 58, 58, 58, 56, 102, 67, 67, 72, 72, 67, 61, 78, 72, 28, 50, 67, 56, 83, 72, 78,
        67, 78, 72, 67, 61, 72, 67, 94, 67, 67, 61, 28, 28, 28, 47, 56, 33, 56, 56, 50, 56, 56, 28, 56,
        56, 22, 22, 50, 22, 83, 56, 56, 56, 56, 33, 50, 28, 56, 50, 72, 50, 50, 50, 33, 26, 33, 58};
    const char *p = s_lv.paper;
    int n = 0, lines = 0;
    if (s_lv.paper_bytes)
        for (; lines < most_lines; ++lines) {
            int k = 0, i, x = 0;
            for (; p[k] && p[k] != '\n'; ++k) {
                const uint8_t c = (uint8_t)p[k];
                if ((x += c >= 32 && c < 127 ? wide[c - 32] : 100) > width) break;
            }
            if (p[k] && p[k] != '\n') {         /* at the last space that fits */
                for (i = k; i && p[i] != ' '; --i) {}
                if (i) k = i;
            }
            if (n + k + 2 > room) break;
            for (i = 0; i < k; ++i) MEM16(at + 2 * n++) = (uint8_t)p[i];
            MEM16(at + 2 * n++) = '\r';
            MEM16(at + 2 * n++) = '\n';
            p += k;
            if (*p == ' ') while (*p == ' ') ++p;
            else if (*p == '\n') ++p;
            if (!*p) break;
        }
    MEM16(at + 2 * n) = 0;
    return n;
}
static void lv_paper_part(const uint8_t *b, int n)
{
    if (n < 2) return;
    if (!b[0]) s_lv.paper_part = s_lv.paper_bytes = 0;
    if (b[0] != s_lv.paper_part || s_lv.paper_bytes + n - 2 > LV_NEWS_ROOM) return;
    memcpy(s_lv.paper + s_lv.paper_bytes, b + 2, n - 2);
    s_lv.paper_bytes += n - 2;
    s_lv.paper[s_lv.paper_bytes] = 0;
    if (++s_lv.paper_part == b[1]) live_game_news();
}
static void lv_friend(const LvFriendIs *f)
{
    int i;
    uint32_t was = 0;
    for (i = 0; i < s_lv.friend_count && s_lv.friends[i].xuid != f->xuid; ++i) {}
    if (i < s_lv.friend_count) was = s_lv.friends[i].state;
    s_lv.friends_new = 1;
    s_lv.news |= 2;
    if (f->gone) {
        if (i < s_lv.friend_count) s_lv.friends[i] = s_lv.friends[--s_lv.friend_count];
        return;
    }
    if (i == s_lv.friend_count) { if (i == 100) return; ++s_lv.friend_count; }
    s_lv.friends[i] = *f;
    s_lv.friends[i].name[15] = 0;
    if (!f->bytes) s_lv.friends[i].data[31] = 0;
    was = f->state & ~was;
    if (was & LV_GOT_REQUEST) s_lv.news |= 1;
    if (was & LV_GOT_INVITE) s_lv.news |= 4;
    if (was & (LV_INVITE_YES | LV_INVITE_NO)) s_lv.news |= 8;
}

/* The game he is in, 0 = none. */
static uint32_t lv_friend_title(const LvFriendIs *f)
{
    uint32_t title = 0;
    if (!(f->state & LV_IS_ONLINE)) return 0;
    if (!f->bytes) memcpy(&title, f->data, 4);
    return title ? title : live_game.title;
}

/* What the server has said since. */
static void lv_poll(void)
{
    static uint8_t b[LV_BODY];
    LvTask *t;
    int kind, n;
    while ((n = ll_recv(&kind, b, sizeof b)) >= 0)
        switch (kind) {
        case LV_SESSION_IS:
            if (n != sizeof s_lv.session) break;
            memcpy(&s_lv.session, b, sizeof s_lv.session);
            if ((t = lv_waiting(LT_SESSION, 0)) != NULL) t->result = 1;
            break;
        case LV_FOUND: {
            LvHit *h = &s_lv.hit[s_lv.hits];
            if (n < (int)sizeof h->f || s_lv.hits == 25) break;
            memcpy(&h->f, b, sizeof h->f);
            if (!lv_waiting(LT_SEARCH, h->f.req)) break;
            h->bytes = n - (int)sizeof h->f;
            memcpy(h->body, b + sizeof h->f, h->bytes);
            ++s_lv.hits;
            break;
        }
        case LV_FOUND_END:
            if (n == 4 && (t = lv_waiting(LT_SEARCH, *(uint32_t *)b)) != NULL) { t->result = 1; live_log("%d matches found\n", s_lv.hits); }
            break;
        case LV_FRIEND_IS:
            if (n == sizeof(LvFriendIs)) lv_friend((const LvFriendIs *)b);
            break;
        case LV_TOLD:
            if (n > 4 && n - 4 <= (int)sizeof s_lv.told[0].body && s_lv.told_in - s_lv.told_out < LV_TOLDS) {
                LvLetter *l = &s_lv.told[s_lv.told_in++ % LV_TOLDS];
                memcpy(&l->from, b, 4);
                l->bytes = n - 4;
                memcpy(l->body, b + 4, n - 4);
            }
            break;
        case LV_MATCH_KEY:
            if (n == sizeof s_lv.key) { memcpy(&s_lv.key, b, sizeof s_lv.key); s_lv.have_key = 1; }
            break;
        case LV_STATS_ARE:
            lv_stats_are(b, n);
            break;
        case LV_BOARD_IS:
            lv_board_is(b, n);
            break;
        case LV_NEWS:
            lv_paper_part(b, n);
            break;
        }
}

static void lv_XOnlineTaskContinue(void)                 /* task: how is it going */
{
    LvTask *t;
    uint32_t r;
    lv_poll();
    t = lv_task(LV_ARG(0));
    if (!t) { LV_DONE(LV_E_FAIL, 1); return; }
    r = t->result;
    switch (t->kind) {
    case LT_LOGON:
        /* A match goes on without the server. */
        r = ll_state() == LL_ON ? 0x1510F0u : ll_state() == LL_CALLING ? 0 : live_game_playing() ? 0x1510F0u : LV_SAY_WRONG;
        if (r == 0x1510F0u && ll_state() == LL_ON) {    /* our name is the one the server has */
            ll_name(s_lv.name, sizeof s_lv.name);
            live_game_named(s_lv.name);
        }
        break;
    case LT_USERS:                      /* "changing", then "changed" */
        r = t->left++ ? 0x1513F1u : 0x1513F0u;
        break;
    case LT_START:
        r = 0;
        break;
    case LT_FRIENDS:
        r = s_lv.friends_end ? 0x1500F0u : s_lv.friends_new ? 0x1500F1u : 0;
        break;
    default:
        if (!r && ll_state() != LL_ON) r = LV_E_FAIL;
    }
    LV_DONE(r, 1);
}

static void lv_XOnlineTaskClose(void)
{
    LvTask *t;
    t = lv_task(LV_ARG(0));
    if (t && t->kind == LT_LOGON) {
        live_log("signed out\n");
        ll_close();
        s_lv.friend_count = 0;
        s_lv.told_in = s_lv.told_out = 0;
        memset(&s_lv.session, 0, sizeof s_lv.session);
    }
    if (t) t->kind = LT_FREE;
    LV_DONE(0, 1);
}

/* ---- signing in ---- */

static void lv_XOnlineGetUsers(void)                 /* accounts on this console: room, how many */
{
    const uint32_t at = LV_ARG(0), count = LV_ARG(1);
    memset((void *)XBOX_PTR(at), 0, 0x70);
    MEM32(at) = 1;                      /* its number comes with the sign-in */
    MEM32(at + 4) = 0x00090000u;
    memcpy((void *)XBOX_PTR(at + 0xC), s_lv.name, 16);
    MEM32(count) = 1;
    LV_DONE(0, 2);
}

static uint32_t s_lv_users;             /* who signs in: the game's table, four of 0x70 bytes */
static void lv_XOnlineLogon(void)                 /* users, services, how many, event, task */
{
    s_lv_users = LV_ARG(0);
    s_lv.friends_new = s_lv.friends_end = 0;
    s_lv.news = 0;
    s_lv.paper_bytes = 0;
    live_log("signing in to %s as %s\n", s_lv.server, s_lv.nameless ? "the PC's Discord account" : s_lv.name);
    if (!ll_open(s_lv.server, live_game.title, s_lv.nameless ? "" : s_lv.name, live_game_play)) { MEM32(LV_ARG(4)) = 0; LV_DONE(0x80151000u, 5); return; }
    lv_begin(LT_LOGON, 0, LV_ARG(4));
    LV_DONE(0, 5);
}
static void lv_XOnlineChangeLogonUsers(void)                 /* users, event, task: guests come and go */
{
    s_lv_users = LV_ARG(0);
    lv_begin(LT_USERS, 0, LV_ARG(2));
    LV_DONE(0, 3);
}
static void lv_XOnlineGetLogonUsers(void)                 /* those signed in */
{
    uint32_t at, i;
    at = lv_mem() + LM_USERS;
    if (s_lv_users)
        for (i = 0; i < 4; ++i) {
            const uint64_t id = ll_xuid();
            const uint32_t from = s_lv_users + 0x70 * i;
            if (MEM8(from + 0xC)) { 
                MEM32(from) = (uint32_t)id;
                MEM32(from + 4) = (uint32_t)(id >> 32);
                if (!i) { memset((void *)XBOX_PTR(from + 0xC), 0, 16); memcpy((void *)XBOX_PTR(from + 0xC), s_lv.name, strlen(s_lv.name)); }
            }
            MEM32(from + 0x6C) = 0;
            memcpy((void *)XBOX_PTR(at + 0x70 * i), (const void *)XBOX_PTR(from), 0x70);
        }
    LV_DONE(at, 0);
}
static void lv_ServerTime(void)                 /* the server's time */
{
    FILETIME t;
    const uint32_t at = LV_ARG(0);
    GetSystemTimeAsFileTime(&t);
    MEM32(at) = t.dwLowDateTime;
    MEM32(at + 4) = t.dwHighDateTime;
    LV_DONE(0, 1);
}

/* ---- open matches ---- */

static int lv_attrs(uint8_t *to, int room, uint32_t at, uint32_t count, int *written)
{
    uint32_t i;
    int n = 0;
    *written = 0;
    for (i = 0; i < count && i < 32; ++i, at += 0x10) {
        LvAttr a;
        const void *from;
        a.id = MEM32(at);
        a.bytes = 8;
        from = (const void *)XBOX_PTR(at + 8);
        if ((a.id & 0xF00000) == 0x100000) {            /* words */
            int k = 0;
            const uint32_t text = MEM32(at + 8);
            if (!text) continue;
            while (k < 31 && MEM16(text + 2 * k)) ++k;
            a.bytes = (uint16_t)(2 * k);
            from = (const void *)XBOX_PTR(text);
        } else if ((a.id & 0xF00000) == 0x200000) {     /* bytes */
            if (!MEM32(at + 8)) continue;
            a.bytes = (uint16_t)min(MEM32(at + 0xC), 256u);
            from = (const void *)XBOX_PTR(MEM32(at + 8));
        }
        if (live_env("LIVE_TRACE")) {
            int k;
            fprintf(stderr, "[LIVE] of a match %X:", a.id);
            for (k = 0; k < a.bytes; ++k) fprintf(stderr, "%s%02X", k % 4 ? "" : " ", ((const uint8_t *)from)[k]);
            fprintf(stderr, "\n");
        }
        a.id &= 0xFFFFF;
        if (n + (int)sizeof a + a.bytes > room) break;
        memcpy(to + n, &a, sizeof a);
        memcpy(to + n + sizeof a, from, a.bytes);
        n += (int)sizeof a + a.bytes;
        ++*written;
    }
    return n;
}

static int lv_session(uint64_t id, const uint8_t open[4], uint32_t attrs, uint32_t count)
{
    uint8_t b[LV_BODY];
    LvSessionPut p;
    int written, n;
    memset(&p, 0, sizeof p);
    p.id = id;
    memcpy(p.open, open, 4);
    n = lv_attrs(b + sizeof p, sizeof b - sizeof p, attrs, count, &written);
    p.attrs = (uint8_t)written;
    memcpy(b, &p, sizeof p);
    return ll_send(LV_SESSION, b, (int)sizeof p + n);
}
/* While we play nobody finds our match. */
static void lv_session_shown(int on)
{
    uint8_t open[4];
    if (!s_lv.session.id) return;
    memcpy(open, s_lv.open, 4);
    if (!on) open[1] = open[3] = 0;
    lv_session(s_lv.session.id, open, 0, 0);
}

static void lv_XOnlineMatchSessionCreate(void)                 /* open one: public filled, public free, private filled, private free, attributes: how many, where; event, task */
{
    int i;
    for (i = 0; i < 4; ++i) s_lv.open[i] = (uint8_t)LV_ARG(i);
    memset(&s_lv.session, 0, sizeof s_lv.session);
    if (!lv_session(0, s_lv.open, LV_ARG(5), LV_ARG(4))) { LV_DONE(LV_E_FAIL, 8); return; }
    lv_begin(LT_SESSION, 0, LV_ARG(7));
    LV_DONE(0, 8);
}
static void lv_XOnlineMatchSessionUpdate(void)                 /* change it: number (two words), the four, attributes, event, task */
{
    int i;
    for (i = 0; i < 4; ++i) s_lv.open[i] = (uint8_t)LV_ARG(2 + i);
    if (s_lv.session.id) lv_session(s_lv.session.id, s_lv.open, LV_ARG(7), LV_ARG(6));
    if (!MEM32(LV_ARG(9))) lv_begin(LT_DONE, 1, LV_ARG(9));
    LV_DONE(0, 10);
}
static void lv_XOnlineMatchSessionGetInfo(void)                 /* task, its number, its key */
{
    memcpy((void *)XBOX_PTR(LV_ARG(1)), &s_lv.session.id, 8);
    memcpy((void *)XBOX_PTR(LV_ARG(2)), s_lv.session.key, 16);
    LV_DONE(0, 3);
}
static void lv_XOnlineMatchSessionDelete(void)                 /* number (two words), event, task */
{
    if (s_lv.session.id) ll_send(LV_SESSION_END, &s_lv.session.id, 8);
    memset(&s_lv.session, 0, sizeof s_lv.session);
    lv_begin(LT_DONE, 1, LV_ARG(3));
    LV_DONE(0, 4);
}

static void lv_XOnlineMatchSearch(void)                 /* search: which way, how many, filters: how many, where; bytes, event, task */
{
    static const uint32_t ids[] = LIVE_SEARCH_IDS;
    enum { most_ids = sizeof ids / sizeof *ids };
    uint8_t b[sizeof(LvSearch) + most_ids * sizeof(LvFilter)];
    LvSearch q;
    const uint32_t which = LV_ARG(0), most = LV_ARG(1), count = LV_ARG(2), at = LV_ARG(3);
    uint32_t i;
    LvTask *t;
    int n = sizeof q;
    memset(&q, 0, sizeof q);
    t = lv_begin(LT_SEARCH, 0, LV_ARG(6));
    q.req = t->req;
    q.most = (uint8_t)min(most, 25u);
    if (which == LIVE_SEARCH_SESSION) memcpy(&q.session, (const void *)XBOX_PTR(at + 8), 8);      /* that very match */
    else for (i = 0; i < count && i < most_ids; ++i) {
        LvFilter f;
        if (MEM32(at + 0x10 * i)) continue;             /* 0xF00000: any */
        f.id = ids[i];
        memcpy(&f.value, (const void *)XBOX_PTR(at + 0x10 * i + 8), 8);
        memcpy(b + n, &f, sizeof f);
        n += sizeof f;
        ++q.filters;
    }
    if (which == LIVE_SEARCH_SESSION && !q.session) q.session = 1;        /* (none: not "any") */
    memcpy(b, &q, sizeof q);
    s_lv.hits = 0;
    if (!ll_send(LV_SEARCH, b, n)) { t->kind = LT_FREE; MEM32(LV_ARG(6)) = 0; LV_DONE(LV_E_FAIL, 7); return; }
    LV_DONE(0, 7);
}
static void lv_XOnlineMatchSearchGetResults(void)                 /* task, where the table is, how many */
{
    uint32_t m, i;
    m = lv_mem();
    for (i = 0; i < (uint32_t)s_lv.hits; ++i) {
        const LvFound *f = &s_lv.hit[i].f;
        const uint32_t at = m + LM_FOUND + LV_FOUND_BYTES * i;
        memset((void *)XBOX_PTR(at), 0, LV_FOUND_BYTES);
        memcpy((void *)XBOX_PTR(at + 4), &f->id, 8);
        MEM32(at + 0xC) = MEM32(at + 0x10) = LV_ADDRESS(f->host);
        memcpy((void *)XBOX_PTR(at + 0x30), f->key, 16);
        MEM32(at + 0x40) = f->open[1];
        MEM32(at + 0x44) = f->open[3];
        MEM32(at + 0x48) = f->open[0];
        MEM32(at + 0x4C) = f->open[2];
        MEM32(at + 0x50) = f->attrs;
        MEM32(m + LM_POINTERS + 4 * i) = at;
    }
    MEM32(LV_ARG(1)) = m + LM_POINTERS;
    MEM32(LV_ARG(2)) = s_lv.hits;
    LV_DONE(0, 3);
}
static const LvHit *lv_hit(const void *id)
{
    int i;
    for (i = 0; i < s_lv.hits; ++i) if (!memcmp(&s_lv.hit[i].f.id, id, 8)) return &s_lv.hit[i];
    return NULL;
}
static void lv_XOnlineMatchSearchParse(void)                 /* one found, how many fields, their types and sizes, where to: its attributes from the first on */
{
    const LvHit *h;
    uint32_t i, to = LV_ARG(3);
    h = lv_hit((const void *)XBOX_PTR(LV_ARG(0) + 4));
    for (i = 0; h && i < LV_ARG(1); ++i) {
        const uint32_t type = MEM32(LV_ARG(2) + 8 * i), room = type ? MEM32(LV_ARG(2) + 8 * i + 4) : 8;
        uint32_t bytes = 0;
        int at = 0;
        if (type == 0x200000) to += 2;
        while (at + (int)sizeof(LvAttr) <= h->bytes) {
            LvAttr a;
            memcpy(&a, h->body + at, sizeof a);
            at += sizeof a;
            if (at + a.bytes > h->bytes) break;
            if (a.id == i + 1) {
                bytes = min(a.bytes, type == 0x100000 ? room - 2 : room);
                memcpy((void *)XBOX_PTR(to), h->body + at, bytes);
                break;
            }
            at += a.bytes;
        }
        if (type == 0x200000) MEM16(to - 2) = (uint16_t)bytes;
        to += room;
    }
    LV_DONE(h ? 0 : LV_E_FAIL, 4);
}
static void lv_XOnlineMatchSearchResultsLen(void)                 /* room for the results */
{
    LV_DONE(LV_ARG(0) * 0x200, 3);
}

/* How far away they are: how many, addresses, numbers, keys, ... where the table goes. (All at once: the server knows.) */
static void lv_XNetQosLookup(void)
{
    uint32_t n, at, i;
    n = min(LV_ARG(0), 25u);
    at = lv_mem() + (n ? LM_PROBE : LM_PROBE_OWN);
    memset((void *)XBOX_PTR(at), 0, 8 + 0x18 * (n ? n : 1));
    MEM32(at) = n ? n : 1;
    for (i = 0; i < (n ? n : 1); ++i) {
        const uint32_t e = at + 8 + 0x18 * i;
        const LvHit *h = n ? lv_hit((const void *)XBOX_PTR(MEM32(LV_ARG(2) + 4 * i))) : NULL;
        MEM8(e) = !n || h ? 3 : 2;
        MEM16(e + 2) = MEM16(e + 4) = 8;                /* sent, answered */
        MEM16(e + 0xE) = MEM16(e + 0xC) = (uint16_t)max(n ? h ? h->f.ping : 999 : ll_ping(), 1);   /* 0: no bar */
    }
    MEM32(LV_ARG(11)) = at;
    LV_DONE(0, 12);
}
static void lv_XNetXnAddrToInAddr(void)                 /* a player's address (0x24 bytes), the match, where the short one goes */
{
    MEM32(LV_ARG(2)) = MEM32(LV_ARG(0));
    LV_DONE(0, 3);
}
static void lv_OwnAddressAndKey(void)                 /* our own address, a new number and key */
{
    memset((void *)XBOX_PTR(LV_ARG(0)), 0, 0x24);
    MEM32(LV_ARG(0)) = LV_ADDRESS(ll_id());
    if (s_lv.session.id) {
        memcpy((void *)XBOX_PTR(LV_ARG(1)), &s_lv.session.id, 8);
        memcpy((void *)XBOX_PTR(LV_ARG(2)), s_lv.session.key, 16);
    }
    LV_DONE(0, 3);
}

/* ---- friends ---- */

static uint64_t lv_xuid(uint32_t at) { uint64_t x; memcpy(&x, (const void *)XBOX_PTR(at), 8); return x; }
static void lv_friend_do(int what, uint64_t xuid)
{
    LvFriendDo d;
    d.what = (uint8_t)what;
    d.xuid = xuid;
    ll_send(LV_FRIEND, &d, sizeof d);
}
static void lv_invite_do(int what, uint64_t xuid, uint64_t session)
{
    LvInviteDo d;
    d.what = (uint8_t)what;
    d.xuid = xuid;
    d.session = session;
    ll_send(LV_INVITE, &d, sizeof d);
}

static void lv_XOnlineFriendsEnumerate(void)                 /* user, event, task */
{
    s_lv.friends_end = 0;
    s_lv.friends_new = 1;
    lv_begin(LT_FRIENDS, 0, LV_ARG(2));
    LV_DONE(0, 3);
}
static void lv_XOnlineFriendsEnumerateFinish(void) { s_lv.friends_end = 1; LV_DONE(0, 1); }
static void lv_XOnlineFriendsGetLatest(void)                 /* user, room for how many, where: how many there are */
{
    uint32_t i, at = LV_ARG(2);
    s_lv.friends_new = 0;
    for (i = 0; i < (uint32_t)s_lv.friend_count && i < LV_ARG(1); ++i, at += 0x56) {
        const LvFriendIs *f = &s_lv.friends[i];
        memset((void *)XBOX_PTR(at), 0, 0x56);
        memcpy((void *)XBOX_PTR(at), &f->xuid, 8);
        memcpy((void *)XBOX_PTR(at + 0xC), f->name, 16);
        MEM32(at + 0x1C) = f->state;
        memcpy((void *)XBOX_PTR(at + 0x20), &f->session, 8);
        memcpy((void *)XBOX_PTR(at + 0x28), &f->session, 8);
        MEM32(at + 0x30) = lv_friend_title(f);
        MEM8(at + 0x34) = min(f->bytes, 32);
        memcpy((void *)XBOX_PTR(at + 0x35), f->data, 32);
    }
    LV_DONE(i, 3);
}
static void lv_XOnlineFriendsRemove(void) { lv_friend_do(LV_F_DROP, lv_xuid(LV_ARG(1))); LV_DONE(0, 2); }
static void lv_XOnlineFriendsRequest(void)                 /* user, his number (two words), .. */
{
    lv_friend_do(LV_F_ASK, lv_xuid(g_esp + 8));
    LV_DONE(0, 4);
}
static void lv_XOnlineFriendsAnswerRequest(void)                 /* user, friend, no / yes / never */
{
    const uint32_t how = LV_ARG(2);
    lv_friend_do(how == 1 ? LV_F_YES : how == 2 ? LV_F_BLOCK : LV_F_NO, lv_xuid(LV_ARG(1)));
    LV_DONE(0, 3);
}
static void lv_XOnlineFriendsGameInvite(void)                 /* user, match (two words), how many, whom */
{
    lv_invite_do(LV_I_SEND, lv_xuid(LV_ARG(4)), lv_xuid(g_esp + 8));
    LV_DONE(0, 5);
}
static void lv_XOnlineFriendsRevokeGameInvite(void)                 /* the same: taken back (nobody named: from everybody) */
{
    lv_invite_do(LV_I_REVOKE, LV_ARG(3) && LV_ARG(4) ? lv_xuid(LV_ARG(4)) : 0, lv_xuid(g_esp + 8));
    LV_DONE(0, 5);
}
static void lv_XOnlineFriendsAnswerGameInvite(void)                 /* user, friend, no / yes */
{
    lv_invite_do(LV_ARG(2) == 1 ? LV_I_YES : LV_I_NO, lv_xuid(LV_ARG(1)), 0);
    LV_DONE(0, 3);
}
static void lv_XOnlineNotificationSetState(void)                 /* user, state, match (two words), bytes, where: what friends see of us */
{
    LvPresence p;
    memset(&p, 0, sizeof p);
    p.state = LV_ARG(1);
    p.session = lv_xuid(g_esp + 12);
    p.bytes = (uint8_t)min(LV_ARG(4), 32u);
    if (LV_ARG(5)) memcpy(p.data, (const void *)XBOX_PTR(LV_ARG(5)), p.bytes); else p.bytes = 0;
    if (!LV_ARG(0)) ll_send(LV_PRESENCE, &p, sizeof p);
    LV_DONE(0, 6);
}
static void lv_XOnlineNotificationIsPending(void)                 /* user, which kind: any news */
{
    const uint32_t bit = 1u << (LV_ARG(1) & 3);
    g_eax = !LV_ARG(0) && s_lv.news & bit;
    if (!LV_ARG(0)) s_lv.news &= ~bit;
    RET(2);
}
static void lv_XOnlineTitleIdIsSameTitle(void) { LV_DONE(LV_ARG(0) == live_game.title, 1); }
static void lv_XOnlineFriendsGetTitleName(void)                 /* a game's name: which, .., room, where */
{
    const char *name = live_game.name;
    uint32_t i;
    if (LV_ARG(0) != live_game.title)
        for (i = 0; i < (uint32_t)s_lv.friend_count; ++i)
            if (lv_friend_title(&s_lv.friends[i]) == LV_ARG(0)) name = (const char *)s_lv.friends[i].data + 4;
    for (i = 0; i <= strlen(name) && i < LV_ARG(2); ++i) MEM16(LV_ARG(3) + 2 * i) = (uint8_t)name[i];
    LV_DONE(0, 4);
}
static void lv_XOnlineMutelistGet(void)                 /* user, room, event, task, where, how many */
{
    MEM32(LV_ARG(5)) = 0;
    lv_begin(LT_DONE, 0x1500F0u, LV_ARG(3));
    LV_DONE(0, 6);
}

/* Are these words decent: how many, where, .., .., task; then task, how many, where the answers go. */
static void lv_XOnlineStringVerifyGetResults(void)
{
    memset((void *)XBOX_PTR(LV_ARG(2)), 0, 4 * LV_ARG(1));
    LV_DONE(0, 3);
}

/* ---- records ---- */

/* A question: number, board, attributes: how many, where. An attribute (0x10): id, type (1 four bytes, 2 eight, 3 a double,
 * 0 none), value. */
static int lv_trace(void)               /* NFL_LIVE_TRACE=1: the records read and written */
{
    static int on = -1;
    if (on < 0) on = live_env("LIVE_TRACE") != NULL;
    return on;
}
static int lv_ask(uint32_t req, uint32_t board, uint64_t whose, uint32_t count, uint32_t at)
{
    uint8_t b[LV_BODY];
    uint32_t i;
    int n = 12;
    memcpy(b, &req, 4);
    memcpy(b + 4, &whose, 8);
    for (i = 0; i < count && n + (int)sizeof(LvStat) <= (int)sizeof b; ++i, at += 0x10) {
        LvStat s;
        memset(&s, 0, sizeof s);
        s.board = board;
        s.id = MEM16(at);
        memcpy(b + n, &s, sizeof s);
        n += sizeof s;
    }
    if (lv_trace()) live_log("ask %X: board %u of %llX, %u\n", req, board, (unsigned long long)whose, count);
    return ll_send(LV_STATS_GET, b, n);
}

static void lv_XOnlineStatRead(void)                 /* read: how many, where (0x18 each), event, task */
{
    uint32_t i;
    LvTask *t;
    t = lv_begin(LT_READ, 0, LV_ARG(3));
    t->count = min(LV_ARG(0), 200u);
    t->specs = LV_ARG(1);
    t->left = (int)t->count;
    t->req = s_lv.next_req = s_lv.next_req + 256 & ~255u;
    s_lv.next_req += 255;
    for (i = 0; i < t->count; ++i) {
        const uint32_t s = t->specs + 0x18 * i;
        if (!lv_ask(t->req + i, MEM32(s + 0xC), lv_xuid(s), MEM32(s + 0x10), MEM32(s + 0x14))) {
            t->kind = LT_FREE;
            MEM32(LV_ARG(3)) = 0;
            LV_DONE(LV_E_FAIL, 4);
            return;
        }
    }
    if (!t->count) t->result = 1;
    LV_DONE(0, 4);
}

static void lv_XOnlineStatReadGetResult(void)                 /* the read is done, put it there: task, how many, where, .., .. (lv_stats_are already has) */
{
    LV_DONE(lv_task(LV_ARG(0)) ? 0 : LV_E_FAIL, 5);
}

/* After a ranked match: records of 0x88 bytes: 0x8001 = these are the values, 0x8003 = add them to the earlier
 * ones, 0x8005 = how it went, for the ratings of both (lv_rate). Each PC writes its own player's. The game waits for the
 * task as long as the server has not said what the earlier ones are. */
static void lv_rate(uint32_t count, uint32_t first, uint32_t at)   /* the two (+8, +0x14), who has won (+0x28: 1 = the first), how
                                                                    * much it counts for each (+0x30, +0x38; less for a short win) */
{
    const uint64_t a = lv_xuid(at + 8), b = lv_xuid(at + 0x14), me = ll_xuid();
    uint32_t i, k, won = 0;
    double v[3];
    LvRate r;
    for (i = 0; i < count && i < 64; ++i, first += 0x88)    /* a tie, or a lost connection: nobody has won, nothing changes */
        if (MEM16(first) == 0x8003 && MEM32(first + 0x14) == 1)
            for (k = 0; k < MEM32(first + 0x1C); ++k) won |= MEM16(MEM32(first + 0x20) + 0x10 * k) == 2;
    memcpy(v, (const void *)XBOX_PTR(at + 0x28), sizeof v);
    if (!won || (a != me && b != me)) return;
    r.with = a == me ? b : a;
    r.won = a == me ? v[0] : 1 - v[0];
    r.weight = a == me ? v[1] : v[2];
    live_log("rating: %s, weight %.2f\n", r.won > 0.5 ? "won" : "lost", r.weight);
    ll_send(LV_RATE, &r, sizeof r);
}
static uint8_t s_lv_add[64][LV_BODY];
static int s_lv_add_bytes[64];
static void lv_write(uint32_t count, uint32_t at, uint32_t task)
{
    LvTask *t = lv_begin(LT_ADD, 0, task);
    const uint32_t first = at;
    uint32_t i, k;
    const uint64_t me = ll_xuid();
    t->req = s_lv.next_req = s_lv.next_req + 256 & ~255u;
    s_lv.next_req += 255;
    for (i = 0; i < count && i < 64; ++i, at += 0x88) {
        const uint32_t type = MEM16(at), attrs = MEM32(at + 0x20), board = MEM32(at + 0x14);
        int n = 0;
        if (type == 0x8005) lv_rate(count, first, at);
        if ((type != 0x8001 && type != 0x8003) || lv_xuid(at + 8) != me) continue;
        for (k = 0; k < MEM32(at + 0x1C) && n + sizeof(LvStat) <= LV_BODY - 4; ++k) {
            const uint32_t a = attrs + 0x10 * k;
            LvStat s;
            memset(&s, 0, sizeof s);
            s.board = board;
            s.id = MEM16(a);
            s.type = (uint8_t)MEM32(a + 4);
            memcpy(&s.value, (const void *)XBOX_PTR(a + 8), s.type == 1 ? 4 : 8);
            if (lv_trace()) live_log("write %X: %u.%u type %u = %llX\n", type, s.board, s.id, s.type, (unsigned long long)s.value);
            memcpy(s_lv_add[i] + n, &s, sizeof s);
            n += sizeof s;
        }
        s_lv_add_bytes[i] = n;
        if (type == 0x8001) ll_send(LV_STATS_PUT, s_lv_add[i], n);
        else if (lv_ask(t->req + i, board, me, MEM32(at + 0x1C), attrs)) ++t->left;
    }
    live_log("records: %u to write, %d to add to\n", count, t->left);
    if (lv_trace()) live_game_records();
    if (!t->left) t->result = 1;
}
static void lv_XOnlineStatWrite(void)                 /* how many, where, event, task */
{
    lv_write(LV_ARG(0), LV_ARG(1), LV_ARG(3));
    LV_DONE(0, 4);
}
static void lv_XOnlineArbitrationReport(void)                 /* a ranked match is over: match, how many, where, .., .., event, task */
{
    lv_write(LV_ARG(1), LV_ARG(2), LV_ARG(6));
    LV_DONE(0, 7);
}

static void lv_stats_are(const uint8_t *body, int bytes)
{
    uint32_t req, i;
    int k;
    LvStat s;
    if (bytes < 4) return;
    memcpy(&req, body, 4);
    i = req & 255;
    body += 4;
    bytes = (bytes - 4) / (int)sizeof s;
    {
        LvTask *t = lv_waiting(LT_READ, req & ~255u);
        if (t && i < t->count) {
            const uint32_t spec = t->specs + 0x18 * i, count = MEM32(spec + 0x10), attrs = MEM32(spec + 0x14);
            for (k = 0; k < bytes && k < (int)count; ++k) {
                memcpy(&s, body + k * sizeof s, sizeof s);
                if (lv_trace()) live_log("told %X: %u.%u type %u = %llX (%X)\n", req, s.board, s.id, s.type, (unsigned long long)s.value, MEM16(attrs + 0x10 * k));
                if (MEM16(attrs + 0x10 * k) != s.id) continue;
                MEM32(attrs + 0x10 * k + 4) = s.type;
                memcpy((void *)XBOX_PTR(attrs + 0x10 * k + 8), &s.value, 8);
            }
            if (!--t->left) t->result = 1;
            return;
        }
    }
    {
        LvTask *t = lv_waiting(LT_ADD, req & ~255u);
        if (!t || i >= 64) return;
        for (k = 0; k < bytes && (k + 1) * (int)sizeof s <= s_lv_add_bytes[i]; ++k) {
            LvStat own;
            memcpy(&s, body + k * sizeof s, sizeof s);
            memcpy(&own, s_lv_add[i] + k * sizeof s, sizeof s);
            if (own.id != s.id || own.type != s.type) continue;
            if (s.type == 3) {
                double a, b;
                memcpy(&a, &s.value, 8);
                memcpy(&b, &own.value, 8);
                a += b;
                memcpy(&own.value, &a, 8);
            } else own.value = s.type == 1 ? (uint32_t)(own.value + s.value) : own.value + s.value;
            memcpy(s_lv_add[i] + k * sizeof s, &own, sizeof own);
        }
        ll_send(LV_STATS_PUT, s_lv_add[i], s_lv_add_bytes[i]);
        if (!--t->left) t->result = 1;
    }
}

/* ---- leaderboards ---- */

/* The game's own page of them: which one, from which place on, 25 players, which values. */
static struct { uint32_t req, all; int rows, values; uint16_t id[LV_ROW_VALUES]; LvBoardRow row[LV_ROWS]; LvBoardValue value[LV_ROWS][LV_ROW_VALUES]; } s_lv_board;

static void lv_XOnlineStatLeaderEnumerate(void)                 /* around whom (none), from, how many, which, how many values, which, event, task */
{
    uint8_t b[sizeof(LvBoardGet) + 2 * LV_ROW_VALUES];
    LvBoardGet q;
    LvTask *t;
    int i;
    t = lv_begin(LT_BOARD, 0, LV_ARG(7));
    memset(&s_lv_board, 0, sizeof s_lv_board);
    s_lv_board.req = q.req = t->req;
    s_lv_board.values = q.values = (uint8_t)min(LV_ARG(4), (uint32_t)LV_ROW_VALUES);
    q.from = LV_ARG(1);
    q.rows = (uint8_t)min(LV_ARG(2), (uint32_t)LV_ROWS);
    q.board = LV_ARG(3);
    for (i = 0; i < q.values; ++i) s_lv_board.id[i] = MEM16(LV_ARG(5) + 2 * i);
    memcpy(b, &q, sizeof q);
    memcpy(b + sizeof q, s_lv_board.id, 2 * q.values);
    if (!ll_send(LV_BOARD_GET, b, (int)sizeof q + 2 * q.values)) {
        t->kind = LT_FREE;
        MEM32(LV_ARG(7)) = 0;
        LV_DONE(LV_E_FAIL, 8);
        return;
    }
    LV_DONE(0, 8);
}

static void lv_board_is(const uint8_t *body, int bytes)
{
    const int row = (int)sizeof(LvBoardRow) + s_lv_board.values * (int)sizeof(LvBoardValue);
    LvBoardIs h;
    LvTask *t;
    int i;
    if (bytes < (int)sizeof h) return;
    memcpy(&h, body, sizeof h);
    t = lv_waiting(LT_BOARD, h.req);
    if (!t || h.req != s_lv_board.req || h.rows > LV_ROWS || h.first + h.count > h.rows || bytes != (int)sizeof h + h.count * row) return;
    body += sizeof h;
    for (i = h.first; i < h.first + h.count; ++i, body += row) {
        memcpy(&s_lv_board.row[i], body, sizeof(LvBoardRow));
        memcpy(s_lv_board.value[i], body + sizeof(LvBoardRow), s_lv_board.values * sizeof(LvBoardValue));
    }
    s_lv_board.all = h.all;
    s_lv_board.rows = h.first + h.count;        /* (they come in order) */
    if (s_lv_board.rows == h.rows) t->result = 1;
    if (lv_trace()) live_log("leaderboard: %u players, %d of %d here\n", h.all, s_lv_board.rows, h.rows);
}

static void lv_XOnlineStatLeaderEnumerateGetResults(void)                 /* task, room for how many players, where (0x2C each), for how many values, where, how many are in it at all, .. here, .., .. */
{
    const uint32_t who = LV_ARG(2), to = LV_ARG(4);
    int i, k, rows;
    if (!lv_task(LV_ARG(0)) || !s_lv_board.values) { LV_DONE(LV_E_FAIL, 9); return; }
    rows = (int)min(min((uint32_t)s_lv_board.rows, LV_ARG(1)), LV_ARG(3) / s_lv_board.values);
    MEM32(LV_ARG(5)) = s_lv_board.all;
    MEM32(LV_ARG(6)) = rows;
    for (i = 0; i < rows; ++i) {
        const LvBoardRow *r = &s_lv_board.row[i];
        const uint32_t u = who + 0x2C * i;
        memset((void *)XBOX_PTR(u), 0, 0x2C);
        memcpy((void *)XBOX_PTR(u), &r->xuid, 8);
        memcpy((void *)XBOX_PTR(u + 0xC), r->name, 15);
        for (k = 0; k < s_lv_board.values; ++k) {
            const uint32_t a = to + 0x10 * (i * s_lv_board.values + k);
            MEM16(a) = s_lv_board.id[k];
            MEM32(a + 4) = s_lv_board.value[i][k].type;
            memcpy((void *)XBOX_PTR(a + 8), &s_lv_board.value[i][k].value, 8);
        }
    }
    LV_DONE(0, 9);
}

/* ---- a match between two ---- */

/* What the two say to each other before it (the game's own words, a socket of its own): through the server. */
static uint32_t lv_tell(uint32_t to, const void *data, uint32_t bytes)
{
    uint8_t b[LV_BODY];
    const uint32_t id = to >> 8;
    if (bytes > 1024) return 0;
    memcpy(b, &id, 4);
    memcpy(b + 4, data, bytes);
    return ll_send(LV_TELL, b, (int)bytes + 4) ? bytes : 0;
}
static uint32_t lv_told(uint32_t to, uint32_t room, uint32_t from, uint32_t port)
{
    lv_poll();
    while (s_lv.told_in != s_lv.told_out) {
        const LvLetter *l = &s_lv.told[s_lv.told_out++ % LV_TOLDS];
        if ((uint32_t)l->bytes > room) continue;
        memcpy((void *)XBOX_PTR(to), l->body, l->bytes);
        if (from) MEM32(from) = LV_ADDRESS(l->from);
        if (port) MEM16(port) = LIVE_LETTER_PORT;
        return l->bytes;
    }
    return 0;
}

/* They are agreed: look for each other, for so long. Then once a frame: 0 = it is decided, NL_AGREED or not. */
static void lv_meet(uint32_t with, uint32_t ms)
{
    s_lv.have_key = 0;
    s_lv.with = with;
    s_lv.until = GetTickCount64() + ms;
    nl_close();
    ll_send(LV_MATCH, &with, 4);
}
static int lv_meeting(int host, const NlPlayer *me)
{
    lv_poll();
    if (s_lv.have_key && nl_state() == NL_CLOSED && s_lv.key.with == s_lv.with) {
        LvPlace at;
        if (ll_place(&at)) nl_open_met(at.ip, at.port, s_lv.key.key, host, me);
        s_lv.have_key = 0;
    }
    return nl_state() != NL_AGREED && nl_state() != NL_GONE && GetTickCount64() < s_lv.until;
}
