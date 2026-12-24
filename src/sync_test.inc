/* The sync test (README "Sync test"): does a match played again from its inputs come out the same? That is what an
 * online match needs: both sides run the whole match and exchange the pads only.
 *   NFL_SYNC_RECORD=<file>  writes every tick's pads, as the game reads them, and what the match looks like.
 *   NFL_SYNC_PLAY=<file>    gives the game those pads again, tick by tick, and compares.
 *   NFL_SYNC_TICKS=<n>      ends it after n ticks (60 a second).
 * As online (0x12D3A0), a tick is 1/60 s (1/30 in the scenes the game shows at that
 * rate) whatever the frame took, and the match's random numbers (0xE5FCA0) start from
 * an agreed seed. The other generator (0xB12680) is not part of the match and not agreed on online. A quick game picks
 * the teams with it, though: so it is agreed on here until the match loads, and then seeded from the clock, to show that
 * the match does without. It is compared too, and may differ. The game's tick (0x74730) calls 0x710E0 once, for the pads. */

#define ST_MAGIC 0x32544E53u        /* "SNT2" */
#define ST_PADS  0x00B37A0Cu        /* 8 pads of 0x244 bytes, the first four are this machine's */
enum { ST_RNG, ST_STATE, ST_BALL, ST_MEN, ST_CLOCKS, ST_SCREEN, ST_PLAY, ST_TEAMS, ST_RNG2, ST_CHECKS };
static const char *const st_names[ST_CHECKS] = {"random numbers", "play state", "ball", "players", "clocks", "screen", "play called", "teams",
                                                "second random numbers (not part of the match)"};
typedef struct { uint32_t v[ST_CHECKS]; uint32_t waits; uint32_t pad[4][15]; } StTick;

static uint32_t st_hash(uint32_t h, uint32_t va, uint32_t bytes)
{
    uint32_t i;
    for (i = 0; i < bytes; i += 4) h = (h ^ MEM32(va + i)) * 16777619u;
    return h;
}

static int s_in_game;
void sub_00077B00(void); void sub_00077B40(void);
static void st_look(uint32_t *v)
{
    const uint32_t depth = MEM32(PT_MENUS + 0x100);
    uint32_t i, side;
    int game = 0;
    memset(v, 0, ST_CHECKS * sizeof *v);
    v[ST_RNG] = st_hash(2166136261u, 0xE5FCA0, 0x1C0);
    v[ST_RNG2] = st_hash(2166136261u, 0xB12680, 0x1C0);
    for (i = 0; i <= depth && i < 32; ++i) {
        const uint32_t s = MEM32(PT_MENUS + 8 * i);
        v[ST_SCREEN] = (v[ST_SCREEN] ^ s) * 16777619u;
        game |= s == PT_GAME;
    }
    s_in_game = game;
    if (!game) return;
    v[ST_TEAMS] = cp_call(sub_00077B00, 0, 0) ^ cp_call(sub_00077B40, 0, 0) * 3;
    v[ST_STATE] = PT_STATE;
    v[ST_BALL] = st_hash(2166136261u, PT_BALL, 12);
    for (i = 0; i < 6; ++i) {
        const uint32_t c = MEM32(0xE6028C + 4 * i);
        if (c) v[ST_CLOCKS] = (v[ST_CLOCKS] ^ MEM32(c + 0x10)) * 16777619u;
    }
    for (side = 0; side < 2; ++side) {
        const uint32_t t = MEM32(0xE60280 + 4 * side), call = t ? MEM32(t + 0xC) : 0;
        uint32_t p = t ? MEM32(t + 4) : 0;
        if (call) v[ST_PLAY] = st_hash(v[ST_PLAY], call + 0xC, 8);
        for (i = 0; p && i < 40; p = MEM32(p + 0x34), ++i) {
            const uint32_t m = MEM32(p + 0x18);
            if (MEM32(p + 0x48) || !m) continue;
            v[ST_MEN] = st_hash(v[ST_MEN], m + 0x30, 0x10);
        }
    }
}

/* Online, a side that has finished loading says so (0x70920, ecx = which wait) and goes on when both have (0x70950):
 * on the same tick for both, however long each took. Offline nobody waits. Here the recording waits ST_WAIT ticks more
 * and keeps the ticks its waits ended on (StTick.waits, a bit each); a playback ends them on the same ones. */
#define ST_WAIT 120u
static int st_mode = -1;                /* 0 off, 1 record, 2 play */
static uint32_t st_tick, st_end[16], st_waiting, st_owed;    /* owed: ended in the recording, we are not there yet */
static int st_trace(void)
{
    static uint32_t from = 1, to;
    if (from > to && !to) { const char *e = getenv("NFL_SYNC_TRACE"); to = 1; from = 2; if (e) sscanf(e, "%u:%u", &from, &to); }
    return st_tick >= from && st_tick <= to;
}
void sub_00070920(void)
{
    const uint32_t id = g_ecx & 15;
    if (st_mode <= 0) { sub_00070920_gen(); return; }
    st_end[id] = st_tick + ST_WAIT;
    if (st_owed >> id & 1) { st_owed &= ~(1u << id); fprintf(stderr, "[SYNC] tick %u: wait %u came too late, loading was slower\n", st_tick, id); }
    else st_waiting |= 1u << id;
    if (st_trace()) fprintf(stderr, "[SYNC] %u wait %u: here\n", st_tick, id);
    RET(0);
}
void sub_00070950(void)
{
    if (st_mode <= 0) { sub_00070950_gen(); return; }
    g_eax = !(st_waiting >> (g_ecx & 15) & 1);
    RET(0);
}
void sub_00070970(void)
{
    if (st_mode <= 0) { sub_00070970_gen(); return; }
    st_waiting &= ~(1u << (g_ecx & 15));
    RET(0);
}
/* The random generators (ecx): who draws or seeds the match's, NFL_SYNC_TRACE=<first tick>:<last>. */
static int np_on(void);                 /* netplay.inc */
void sub_00048B50(void)
{
    if ((st_mode > 0 || np_on()) && g_ecx == 0xE5FCA0 && st_trace()) {
        const uint32_t from = MEM32(g_esp) == 0x48B9E ? MEM32(g_esp + 8) : MEM32(g_esp);
        fprintf(stderr, "[SYNC] %u draw from %X", st_tick, from);
        if (from == 0x26A2C2)                   /* one more to choose from at random, sorted by a drawn number: who offers what */
            fprintf(stderr, " list %X, %X %X %X from %X", g_edi, MEM32(g_esp + 0x14), MEM32(g_esp + 0x20), MEM32(g_esp + 0x24), MEM32(g_esp + 0x1C));
        fprintf(stderr, "\n");
    }
    sub_00048B50_gen();
}
/* A condition of what the commentators and scenes choose from (ecx the file, edx the event, its number, where the value goes). */
void sub_000DCA40(void)
{
    const uint32_t file = g_ecx, who = g_edx, kind = MEM32(g_esp + 4), out = MEM32(g_esp + 8);
    sub_000DCA40_gen();
    if ((st_mode > 0 || np_on()) && st_trace())
        fprintf(stderr, "[SYNC] %u condition %X of %X, event %X: %d, %.9g\n", st_tick, kind, file, MEM32(who), (int)g_eax, MEMF(out));
}
/* A fact a condition asks for (edx its number in the table at 0xA8D850: type, how, the function that tells). */
void sub_000DBA30(void)
{
    const uint32_t fact = g_edx, out = MEM32(g_esp + 8);
    sub_000DBA30_gen();
    if ((st_mode > 0 || np_on()) && st_trace())
        fprintf(stderr, "[SYNC] %u fact %X from %X: %.9g\n", st_tick, fact, MEM32(0xA8D858 + 12 * fact), MEMF(out + 4));
}
void sub_00048BE0(void)
{
    if ((st_mode > 0 || np_on()) && g_ecx == 0xE5FCA0) fprintf(stderr, "[SYNC] %u seed %X from %X\n", st_tick, g_edx, MEM32(g_esp));
    sub_00048BE0_gen();
}

extern void sub_000710E0_gen(void);
static void np_tick(void);              /* netplay.inc */
void sub_000745F0(void); void sub_000E3350(void);
void sub_000710E0(void)
{
    static FILE *f;
    static int mixed;
    static uint32_t last, bad[ST_CHECKS], first[ST_CHECKS];
    StTick t, was;
    uint32_t i, k;

    if (st_mode == 0) { sub_000710E0_gen(); np_tick(); return; }
    if (st_mode < 0) {
        const char *r = getenv("NFL_SYNC_RECORD"), *p = getenv("NFL_SYNC_PLAY"), *n = getenv("NFL_SYNC_TICKS");
        uint32_t head[2] = {ST_MAGIC, 20040720u};
        const uint32_t ecx = g_ecx, edx = g_edx;
        st_mode = 0;
        if (r && *r) { f = fopen(r, "wb"); st_mode = 1; if (f) fwrite(head, 4, 2, f); }
        else if (p && *p) { f = fopen(p, "rb"); st_mode = 2; if (f && (fread(head, 4, 2, f) != 2 || head[0] != ST_MAGIC)) { fclose(f); f = NULL; } }
        if (st_mode && !f) { fprintf(stderr, "[SYNC] cannot use the file\n"); st_mode = 0; }
        if (st_mode) {
            last = n ? (uint32_t)strtoul(n, NULL, 0) : 0;
            cp_call(sub_000745F0, 1, 0);
            cp_call(sub_00048BE0, 0xE5FCA0, head[1]);
            cp_call(sub_00048BE0, 0xB12680, head[1] + 1);
            cp_call(sub_000E3350, 0, 0);        /* the time of day, drawn at power-on and used by the first match's
                                                 * weather: online the agreed settings have it (0x2A0C80) */
            fprintf(stderr, "[SYNC] %s\n", st_mode == 1 ? "recording" : "playing back");
        }
        g_ecx = ecx; g_edx = edx;
        if (!st_mode) { sub_000710E0_gen(); return; }
    }
    sub_000710E0_gen();
    st_look(t.v);
    if (st_trace())                                             /* the match's settings and weather */
        for (i = 0; i < 0x2E0; i += 32) {
            fprintf(stderr, "[SYNC] %u at %X:", st_tick, 0xE5FF80 + i);
            for (k = 0; k < 32; k += 4) fprintf(stderr, " %08X", MEM32(0xE5FF80 + i + k));
            fprintf(stderr, "\n");
        }
    if (s_in_game && !mixed) {
        mixed = 1;
        cp_call(sub_00048BE0, 0xB12680, GetTickCount());
    }
    for (i = 0; i < 4; ++i) {
        const uint32_t p = ST_PADS + 0x244 * i;
        t.pad[i][0] = MEM32(p + 0x154); t.pad[i][1] = MEM32(p + 0x158); t.pad[i][2] = MEM32(p + 0x170);
        for (k = 0; k < 12; ++k) t.pad[i][3 + k] = MEM32(p + 0x1E4 + 8 * k);
    }
    if (st_mode == 1) {
        t.waits = 0;
        for (i = 0; i < 16; ++i)
            if ((st_waiting >> i & 1) && st_tick >= st_end[i]) t.waits |= 1u << i;
        st_waiting &= ~t.waits;
        fwrite(&t, sizeof t, 1, f);
        if (st_tick % 60 == 0) fflush(f);
        if (++st_tick == last) { fclose(f); fprintf(stderr, "[SYNC] recorded %u ticks\n", st_tick); fflush(stderr); ExitProcess(0); }
        return;
    }
    if (st_tick && st_tick % 3000 == 0) fprintf(stderr, "[SYNC] at tick %u\n", st_tick);
    if ((last && st_tick == last) || fread(&was, sizeof was, 1, f) != 1) {
        fprintf(stderr, "[SYNC] played %u ticks\n", st_tick);
        for (i = 0; i < ST_CHECKS; ++i)
            if (bad[i]) fprintf(stderr, "[SYNC]   %s: %u differ, first at tick %u\n", st_names[i], bad[i], first[i]);
            else fprintf(stderr, "[SYNC]   %s: the same\n", st_names[i]);
        fflush(stderr);
        ExitProcess(0);
    }
    for (i = 0; i < ST_CHECKS; ++i)
        if (was.v[i] != t.v[i] && !bad[i]++) {
            first[i] = st_tick;
            fprintf(stderr, "[SYNC] tick %u: %s differ (%08X, was %08X)\n", st_tick, st_names[i], t.v[i], was.v[i]);
        }

    for (i = 0; i < 4; ++i) {
        const uint32_t p = ST_PADS + 0x244 * i;
        MEM32(p + 0x154) = was.pad[i][0]; MEM32(p + 0x158) = was.pad[i][1]; MEM32(p + 0x170) = was.pad[i][2];
        for (k = 0; k < 12; ++k) MEM32(p + 0x1E4 + 8 * k) = was.pad[i][3 + k];
    }
    st_owed |= was.waits & ~st_waiting;
    st_waiting &= ~was.waits;
    ++st_tick;
}
