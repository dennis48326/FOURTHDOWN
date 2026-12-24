/* A match between two copies of the game (README "Two copies"). The game's own online play does the work: once both have
 * the same agreement it exchanges the pads and nothing else, tick by tick. Xbox Live, which found the opponent, signed the
 * players in and carried the packets, is replaced here: its few functions the online match needs are answered while a
 * session of ours is on, and are the game's own otherwise.
 *   NFL_NET=host:<port>            waits for the other side in the main menu
 *   NFL_NET=join:<address:port>    calls it (NFL_NET_PORT: our own port, 0 = any)
 *   NFL_NET_NAME=<name>            what the other side sees
 *   NFL_NET_QUARTER=<0..31>        (tests, the host's) the game's quarter setting; 1 = 5:00
 *   NFL_NET_AFTER=<ms>             (tests) only so long after start-up
 *   NFL_NET_KEEP=1                 (tests) goes on when the two matches are no longer the same */
#include <stdarg.h>
#include "net_link.h"

#define NP_PROTOCOL 1u
#define NP_SOCKET   0x00BB7A08u         /* the game's match socket */
#define NP_PEER     0x0100007Fu         /* the other side's address, as far as the game knows */
#define NP_PORT     32000u
#define NP_AGREED   0x00C893A0u         /* the agreement: two times four users, two players, settings, seed (0x12C390) */
#define NP_OWN      0x00BB81C8u         /* our four users of 0x30 bytes: name, number, flags */
#define NP_OTHER    0x00BB8288u         /* the other side's */
#define NP_SLOTS    0x00C6CB08u         /* everybody in the match, 8 of 0x3C bytes: in use, ours, which, name, number */
#define NP_MAIN     0x00BD7D9Cu
enum { NP_NO, NP_CALLING, NP_MATCH, NP_LEFT, NP_ENDED };

static struct {
    int read, state, side, lost, led;
    NlPlayer me;
    int keep, bad[NL_CHECKS], differ;
    uint32_t tick, first[NL_CHECKS];
    struct { uint32_t tick; uint16_t v[NL_CHECKS]; } own[512];
    NlChecks batch;
    ULONGLONG told;
} s_np;
static const char *const np_names[NL_CHECKS] = {"random numbers", "play state", "ball", "players", "clocks", "settings"};

/* Both copies' lines have the same clock (this PC's), in seconds. */
static void np_log(const char *format, ...)
{
    char text[512];
    va_list v;
    va_start(v, format);
    vsnprintf(text, sizeof text, format, v);
    va_end(v);
    fprintf(stderr, "[NET] %.2f %s", GetTickCount64() % 10000000 / 1000.0, text);
}

static int np_on(void) { return s_np.state == NP_MATCH; }
void netplay_quit(void) { if (s_np.state) nl_close(); s_np.state = NP_NO; }

/* Is this a packet the game would send? It did not have to ask: Xbox Live let nobody else in. Pads: 1, then the tick and
 * records whose first byte says how long they are (0x70570), or one byte that asks for them again; a hello or its
 * answer: 7 and a number. The leagues' (5) are not used here. */
static int np_sound(const uint8_t *b, int n)
{
    const int kind = b[0] & 0x3F;
    int at = 2;
    if (kind == 7) return n == 2;
    if (b[0] != 1 || n < 2 || n > 0x201) return 0;
    while (at < n) at += (int)MEM32(0x4E9540 + 4 * (b[at] & 31));
    return at == n;
}

/* The match socket: open (0x3D1350, ecx = its five words; address, port, where to), close, send, receive. */
static void np_open(void (*own)(void))
{
    const uint32_t s = g_ecx;
    if (!np_on()) { own(); return; }
    MEM32(s) = s == NP_SOCKET ? 1 : 0xFFFFFFFF;
    MEM32(s + 4) = MEM32(s + 8) = MEM32(s + 12) = MEM32(s + 16) = 0;
    g_eax = s == NP_SOCKET;
    RET(3);
}
void sub_003D1350(void) { np_open(sub_003D1350_gen); }
void sub_003D13B0(void) { np_open(sub_003D13B0_gen); }
void sub_003D1410(void)
{
    if (!np_on()) { sub_003D1410_gen(); return; }
    MEM32(g_ecx) = 0xFFFFFFFF;
    RET(0);
}
void sub_003D1490(void)                 /* edx data; length, address, port */
{
    const uint32_t bytes = MEM32(g_esp + 4);
    if (!np_on()) { sub_003D1490_gen(); return; }
    g_eax = g_ecx == NP_SOCKET && bytes <= 1024 && nl_send((const void *)XBOX_PTR(g_edx), (int)bytes) ? bytes : 0;
    RET(3);
}
void sub_003D1520(void)                 /* edx room; its size, where the sender's address and port go */
{
    const uint32_t room = MEM32(g_esp + 4), from = MEM32(g_esp + 8), port = MEM32(g_esp + 12);
    uint8_t b[1100];
    int n = 0;
    if (!np_on()) { sub_003D1520_gen(); return; }
    if (g_ecx == NP_SOCKET)
        while ((n = nl_recv(b, sizeof b)) > 0) {
            if ((uint32_t)n <= room && np_sound(b, n)) break;
        }
    if (n > 0) {
        memcpy((void *)XBOX_PTR(g_edx), b, n);
        if (from) MEM32(from) = NP_PEER;
        if (port) MEM16(port) = (uint16_t)NP_PORT;
    }
    g_eax = n > 0 ? n : 0;
    RET(3);
}

/* Is the cable in; how is the sign-in; close or open the Xbox Live session to somebody; send the profile. */
void sub_00045F20(void) { if (!np_on()) { sub_00045F20_gen(); return; } MEM32(0xB122B0) = 1; RET(0); }
void sub_0012C7F0(void) { if (!np_on()) { sub_0012C7F0_gen(); return; } g_eax = 1; RET(0); }
void sub_0029FDD0(void) { if (!np_on()) { sub_0029FDD0_gen(); return; } RET(0); }
void sub_0012A2F0(void) { if (!np_on()) { sub_0012A2F0_gen(); return; } RET(0); }

/* Is the player on this pad (ecx) signed in? After the final whistle only those may use the menu. */
void sub_0029A570(void)
{
    if (!np_on()) { sub_0029A570_gen(); return; }
    g_eax = !g_ecx;
    RET(0);
}

/* Somebody leaves the table of players (ecx), without the voice chat. */
void sub_0029A3D0(void)
{
    const uint32_t at = NP_SLOTS + 0x3C * (g_ecx & 7);
    if (!np_on()) { sub_0029A3D0_gen(); return; }
    if (MEM32(at)) --MEM32(0xC6CCE8);
    memset((void *)XBOX_PTR(at), 0, 0x3C);
    RET(0);
}

/* The table of players from both sides' four users (ecx = our side): a side's four pads follow each other. */
void sub_00128260(void)
{
    int side, i;
    if (!np_on()) { sub_00128260_gen(); return; }
    memset((void *)XBOX_PTR(NP_SLOTS), 0, 8 * 0x3C);
    MEM32(0xC6CCE8) = 0;
    for (side = 0; side < 2; ++side)
        for (i = 0; i < 4; ++i) {
            const uint32_t from = (side == s_np.side ? NP_OWN : NP_OTHER) + 0x30 * i, at = NP_SLOTS + 0x3C * (4 * side + i);
            if (!MEM16(from)) continue;
            MEM32(at) = 1;
            MEM32(at + 4) = side == s_np.side;
            MEM32(at + 8) = i;
            memcpy((void *)XBOX_PTR(at + 0x10), (const void *)XBOX_PTR(from), 0x20);
            memcpy((void *)XBOX_PTR(at + 0x30), (const void *)XBOX_PTR(from + 0x20), 12);
            ++MEM32(0xC6CCE8);
        }
    RET(0);
}

/* The pads of a tick are not both there (ecx = 1): the game's wait, at once over when the other side has left. */
void sub_0012D370(void); void sub_00070870(void);
void sub_0012DDC0(void)
{
    if (np_on() && g_ecx == 1 && nl_gone() && !s_np.lost) {
        s_np.lost = 1;
        np_log("tick %u: the other side has left\n", s_np.tick);
        cp_call(sub_0012D370, 1, 0);    /* "Connection with opponent lost" */
        g_ecx = 1;
    }
    sub_0012DDC0_gen();
}

/* ---- the start ---- */

void sub_00146820(void); void sub_00146850(void); void sub_00128D70(void); void sub_00128D90(void);
void sub_00083020(void); void sub_002A0BB0(void); void sub_00129260(void); void sub_000C0110(void);

static void np_user(uint32_t at, const NlPlayer *p, int side)
{
    memcpy((void *)XBOX_PTR(at), p->name, 0x20);
    MEM32(at + 0x20) = 0x4E464C00u + side;      /* its number: any, but another for each */
    MEM32(at + 0x24) = 0x00090000u;
}

/* The host's: its settings (quarters, difficulty, weather, time of day ...) and the seed of the random numbers. */
static void np_agreement(void)
{
    const uint32_t a = NP_AGREED;
    const char *quarter = getenv("NFL_NET_QUARTER");
    int side;
    memset((void *)XBOX_PTR(a), 0, NL_AGREEMENT);
    if (quarter) MEM32(0xE6000C) = strtoul(quarter, NULL, 0) & 31;
    cp_call(sub_002A0BB0, a + 0x190, 0);
    np_user(a, nl_peer(), 1);
    for (side = 0; side < 2; ++side) {
        const uint32_t p = a + 0xC0 + 0x60 * side;
        memcpy((void *)XBOX_PTR(p), side ? nl_peer()->name : s_np.me.name, 0x20);
        MEM32(p + 0x50) = 0x4E464C00u + side;
        MEM32(p + 0x54) = 0x00090000u;
        MEM32(p + 0x58) = (side ? 20u : 21u) | 1u << 26;        /* the team it starts with, how many players */
    }
    MEM32(a + 0x180) = GetTickCount();
    MEM32(a + 0x194) = GetTickCount() * 2654435761u ^ GetCurrentProcessId();
    MEM32(a + 0x198) = cp_call(sub_00129260, 0, 0);
    MEM32(a + 0x19C) = 0x40001400u;
}

/* Into the online part of the game, as its menus would (0x146ED0), and on to the match (0x129780): the next frame's
 * 0x12D900 starts it (0x12D3A0). */
static void np_begin(uint32_t ctx)
{
    uint8_t agreed[NL_AGREEMENT];
    s_np.side = !nl_is_host();
    s_np.state = NP_MATCH;
    s_np.lost = s_np.differ = 0;
    s_np.tick = 0; s_np.led = 0;
    memset(s_np.bad, 0, sizeof s_np.bad);
    memset(s_np.own, 0xFF, sizeof s_np.own);
    cp_call(sub_00083020, 0, 0);                                /* what the commentators remember of an earlier match: they choose
                                                                 * their lines with the random numbers of the match */
    memset((void *)XBOX_PTR(0xBE5B70), 0, 12);                  /* the ball still lies where the last match left it */
    cp_call(sub_002A0BB0, NP_AGREED + 0x190, 0);                /* keeps our own settings for afterwards (0x2A0D10) */
    nl_agreed(agreed);
    memcpy((void *)XBOX_PTR(NP_AGREED), agreed, NL_AGREEMENT);
    cp_call(sub_000C0110, ctx, 0);                              /* both with the rosters of the disc */
    memset((void *)XBOX_PTR(NP_OWN), 0, 0xC0);
    memset((void *)XBOX_PTR(NP_OTHER), 0, 0xC0);
    np_user(NP_OWN, &s_np.me, s_np.side);
    np_user(NP_OTHER, nl_peer(), !s_np.side);
    memset((void *)XBOX_PTR(0xC6CEC4), 0, 0x80);
    memcpy((void *)XBOX_PTR(0xC6CEC4), s_np.me.name, 0x20);
    memcpy((void *)XBOX_PTR(0xBB8028), nl_peer()->name, 0x20);
    MEM32(0xBB8048) = 0x4E464C00u + !s_np.side; MEM32(0xBB804C) = 0x00090000u;
    MEM32(0xB122B0) = 1;                                        /* the cable */
    MEM32(0xBB7F44) = 1;                                        /* online */
    MEM32(0xBB7F40) = 1;                                        /* in the online menus */
    MEM32(0xBB7FEC) = 0;                                        /* not ranked */
    MEM32(0xBB801C) = 0;                                        /* our first user is the player, on the first pad */
    MEM32(0xBB7F58) = 0;
    MEM32(0xBD7D98) = 1;
    MEM32(NP_MAIN) = ctx;
    MEM32(0xBB8020) = NP_PEER; MEM32(0xBB8024) = NP_PORT;
    cp_call(sub_00146820, 0, 0);
    np_log("rosters and menus loaded\n");
    cp_call(sub_00128D70, 0, 0);
    MEM32(0xBB7F4C) = 1;
    MEM32(0xBB800C) = s_np.side;
    MEM32(0xBB7F48) = 1;
    np_log("starting as side %d, seed %08X, settings %08X\n", s_np.side, MEM32(NP_AGREED + 0x194), MEM32(NP_AGREED + 0x190));
}

/* The match is over and its screens are gone: from here on Xbox Live's functions are the game's own again. After a lost
 * connection the game goes to its title, from where it may start a match of the computer's, so this does not wait for
 * the main menu; the rest of the clean-up does. */
static void np_leave(void)
{
    if (s_np.state != NP_MATCH) return;
    np_log("the online match is over\n");
    nl_close();
    MEM32(0xBB7F44) = 0;
    s_np.state = NP_LEFT;
}

/* After every picture. */
void netplay_frame(void)
{
    static int idle;
    const uint32_t depth = MEM32(PT_MENUS + 0x100);
    uint32_t i;
    int over = np_on() && !MEM32(0xBB7F4C) && !MEM32(0xBB7F48);
    for (i = 0; over && i <= depth && i < 32; ++i) over = MEM32(PT_MENUS + 8 * i) != PT_GAME;
    idle = over ? idle + 1 : 0;
    if (idle >= 30) np_leave();
}

static void np_end(uint32_t ctx)
{
    void sub_000F3500(void);
    char text[256];
    int i;
    np_leave();
    nl_stats(text, sizeof text);
    np_log("back in the main menu after %u ticks; %s\n", s_np.tick, text);
    for (i = 0; i < (int)NL_CHECKS; ++i)
        if (s_np.bad[i]) np_log("  %s: %d differ, first at tick %u\n", np_names[i], s_np.bad[i], s_np.first[i]);
    if (!s_np.differ) np_log("  the two matches were the same\n");
    cp_call(sub_00128D90, 0, 0);
    cp_call(sub_00146850, 0, 0);
    cp_call(sub_000F3500, ctx, 0);
    MEM32(0xBB7F40) = MEM32(0xBB7F44) = 0;
    cp_call(sub_000C0110, ctx, 0);
    s_np.state = NP_ENDED;
}

static ULONGLONG s_np_start;
static void np_read(void)
{
    const char *e = getenv("NFL_NET"), *name = getenv("NFL_NET_NAME"), *port = getenv("NFL_NET_PORT"), *k = getenv("NFL_NET_KEEP"), *wait = getenv("NFL_NET_AFTER");
    int i, ok;
    if (e && *e && wait && GetTickCount64() - s_np_start < strtoul(wait, NULL, 0)) return;
    s_np.read = 1;
    if (!e || !*e) return;
    s_np.keep = k && *k == '1';
    s_np.me.protocol = NP_PROTOCOL;
    s_np.me.game = st_hash(2166136261u, 0x4E0000, 0x20000) ^ (uint32_t)sizeof(NlChecks);    /* the game's constants: another release has others */
    if (!name || !*name) name = strncmp(e, "host", 4) ? "Guest" : "Host";
    for (i = 0; i < 15 && name[i]; ++i) s_np.me.name[i] = (uint8_t)name[i];
    if (!strncmp(e, "host:", 5)) ok = nl_open(atoi(e + 5), NULL, &s_np.me);
    else if (!strncmp(e, "join:", 5)) ok = nl_open(port ? atoi(port) : 0, e + 5, &s_np.me);
    else ok = 0;
    np_log("%s: %s\n", e, ok ? "waiting for the other side" : "did not work");
    if (ok) s_np.state = NP_CALLING;
}

/* Once a frame, from the menus. */
static void np_run(uint32_t ctx)
{
    const int main_menu = MEM32(ctx + 8 * MEM32(ctx + 0x100)) == PT_MAIN;
    uint8_t agreed[NL_AGREEMENT];
    static int quiet;
    static ULONGLONG last;
    const ULONGLONG now = GetTickCount64();
    static uint32_t shown;
    const uint32_t top = MEM32(ctx + 8 * MEM32(ctx + 0x100));
    if (s_np.state == NP_MATCH && top != shown) np_log("screen %X (%u deep), session %u\n", top, MEM32(ctx + 0x100), MEM32(0xBB7F4C));
    shown = top;
    /* The menu itself has to be running, on both sides: not one of the questions it opens with ("Save your VIP now?"),
     * under which the match could not start. */
    if (!s_np_start) s_np_start = now;
    quiet = main_menu && now - last < 250 ? quiet + 1 : 0;
    last = now;
    if (quiet < 60 && s_np.state != NP_MATCH) return;
    if (!s_np.read) np_read();
    if (s_np.state == NP_CALLING && main_menu) {
        static int offered;
        MEMF(0xAE3A28) = 30.0f;     /* seconds until the menu left alone gives way to the title and a match of the computer's */
        nl_pump();
        if (nl_gone()) { np_log("no match\n"); netplay_quit(); return; }
        if (nl_is_host() && nl_peer() && !offered) {
            offered = 1;
            np_agreement();
            nl_offer((const void *)XBOX_PTR(NP_AGREED));
        }
        if (nl_agreed(agreed)) { np_log("agreed\n"); np_begin(ctx); }
    } else if ((np_on() || s_np.state == NP_LEFT) && main_menu && !MEM32(0xBB7F4C) && !MEM32(0xBB7F48))
        np_end(ctx);
}

/* ---- are the two matches the same? ---- */

/* The score: each team on the field (0xE60280, 0xE60284) has at +8 its block of points and timeouts left.
 * Tests, the same in both copies: NFL_NET_LEAD=<points> is a head start for one team, since two of NFL_PAD_RANDOM never
 * score and play overtime after overtime; NFL_NET_CLOCK=<seconds>[:<quarter>] is the most a quarter's clock shows, and
 * the quarter the first play is in. */
static void np_score(uint32_t *sum)
{
    static int lead = -1, skip;
    static float clock;
    static uint32_t quarter;
    const uint32_t t0 = MEM32(0xE60280), t1 = MEM32(0xE60284), c = MEM32(0xE6028C);
    uint32_t a, b;
    if (lead < 0) {
        const char *e = getenv("NFL_NET_LEAD");
        lead = e ? atoi(e) : 0;
        e = getenv("NFL_NET_CLOCK");
        if (e) sscanf(e, "%f:%d", &clock, &skip);
    }
    if (!PT_STATE || !t0 || !t1 || !(a = MEM32(t0 + 8)) || !(b = MEM32(t1 + 8))) return;
    if (a > b) { const uint32_t x = a; a = b; b = x; }          /* (the two change places) */
    if (MEM32(0xE602C4) != quarter) np_log("tick %u: quarter %u, %u to %u\n", s_np.tick, quarter = MEM32(0xE602C4), MEM32(a), MEM32(b));
    if (lead && PT_STATE == 14 && !s_np.led) {
        s_np.led = 1;
        MEM32(a) += lead;
        if (skip) MEM32(0xE602C4) = skip;
    }
    if (clock && PT_STATE == 14 && c && MEMF(c + 0x10) > clock) MEMF(c + 0x10) = clock;
    *sum = st_hash(st_hash(st_hash(*sum, a, 8), b, 8), 0xE602C4, 4);
}

/* NFL_NET_DUMP=<file>:<tick>,g<tick>,...  writes the game's variables on these ticks (g: of play), to compare two copies. */
static void np_dump(uint32_t at)
{
    static const char *e;
    static int init;
    static uint32_t play;
    const char *t;
    play = s_in_game ? play + 1 : 0;
    if (!init) { init = 1; e = getenv("NFL_NET_DUMP"); }
    if (!e || !(t = strrchr(e, ':'))) return;
    for (++t; *t; t += strcspn(t, ","), t += *t == ',')
        if (*t == 'g' ? play && strtoul(t + 1, NULL, 0) == play : strtoul(t, NULL, 0) == at) {
            char name[300];
            FILE *f;
            snprintf(name, sizeof name, "%.*s.%.*s", (int)(strrchr(e, ':') - e), e, (int)strcspn(t, ","), t);
            f = fopen(name, "wb");
            if (f) { fwrite((const void *)XBOX_PTR(0xA60000), 1, 0x900000, f); fclose(f); }
        }
}

/* Every tick, before its pads are used. The game compares one byte of the random numbers a tick, which does not notice a
 * ball that lies elsewhere; so both sides send short checksums of what matters as well. */
static void np_tick(void)
{
    uint32_t v[ST_CHECKS], sum[NL_CHECKS], i, k;
    const uint32_t at = MEM32(0xB350F0) - MEM32(0xB350F8);      /* the tick now played: pads are sent so many ahead, and the
                                                                 * game changes that number, each side its own */
    static NlChecks c;
    static int have;
    if (!np_on() || !cp_call(sub_00070870, 0, 0)) return;
    if (!s_np.tick) have = 0;
    if (!s_np.tick) np_log("exchanging pads, %u ticks ahead\n", MEM32(0xB350F8));
    ++s_np.tick;
    st_tick = at;                               /* (NFL_SYNC_TRACE) */
    st_look(v);
    np_dump(at);
    sum[0] = v[ST_RNG]; sum[1] = v[ST_STATE]; sum[2] = v[ST_BALL]; sum[3] = v[ST_MEN]; sum[4] = v[ST_CLOCKS];
    if (!PT_STATE) sum[2] = sum[3] = sum[4] = 0;    /* not loaded yet: what an earlier match left */
    sum[5] = s_in_game ? st_hash(st_hash(2166136261u, 0xE5FF84, 0x100), 0xE60180, 0x10) : 0;
    if (s_in_game) np_score(&sum[1]);
    s_np.own[at % 512].tick = at;
    if (at % NL_BATCH == 0) s_np.batch.tick = at;
    for (i = 0; i < NL_CHECKS; ++i) s_np.batch.v[at % NL_BATCH][i] = s_np.own[at % 512].v[i] = (uint16_t)(sum[i] ^ sum[i] >> 16);
    if (at % NL_BATCH == NL_BATCH - 1 && s_np.batch.tick == at - (NL_BATCH - 1)) nl_send_checks(&s_np.batch);
    while (have || (have = nl_recv_checks(&c)) != 0) {
        if ((int)(c.tick + NL_BATCH - 1 - at) > 0) break;   /* the other side is ahead: later */
        have = 0;
        for (k = 0; k < NL_BATCH; ++k) {
            const uint32_t t = c.tick + k, o = t % 512;
            if (s_np.own[o].tick != t) continue;            /* (long ago) */
            for (i = 0; i < NL_CHECKS; ++i)
                if (s_np.own[o].v[i] != c.v[k][i] && !s_np.bad[i]++) {
                    s_np.first[i] = t;
                    s_np.differ = 1;
                    np_log("tick %u: %s differ\n", t, np_names[i]);
                }
        }
    }
    if (s_np.differ && !s_np.keep) MEM32(0xB37A00) = 1;     /* the game's own "a network problem has been encountered" */
    if (GetTickCount64() - s_np.told > 10000) {
        char text[256];
        s_np.told = GetTickCount64();
        nl_stats(text, sizeof text);
        np_log("tick %u (%u ahead)%s; %s\n", at, MEM32(0xB350F8), s_np.differ ? " NOT THE SAME" : "", text);
    }
}
