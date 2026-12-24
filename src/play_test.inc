/* TEST in the play designer (README "Test a play"). The designer (another process, launcher.cpp nfl_designer_run) asks
 * in shared memory (launcher.h NflDesignerLink) for two teams and their plays; the game starts a full scrimmage with
 * them from whatever menu it is in, or again from the scrimmage it is in, gives both sides their calls and fills the
 * play clock. Every frame it writes down where the 22 players and the ball are; the designer draws them. */

/* NFL_TRACE_PRACTICE=1: the game's play state, play-call event, calls and clocks, each time one changes. */
static void trace_practice(uint32_t swaps)
{
    static int on = -1;
    static uint32_t was[16];
    uint32_t now[16], i;
    const uint32_t off = MEM32(0xE60280), def = MEM32(0xE60284), oc = off ? MEM32(off + 0xC) : 0, dc = def ? MEM32(def + 0xC) : 0;
    if (on < 0) on = getenv("NFL_TRACE_PRACTICE") != NULL;
    if (!on) return;
    now[0] = MEM32(0xE602B8); now[1] = MEM32(0xB616C0); now[2] = MEM32(0xE602B4); now[3] = MEM32(0xE5FF80);
    now[4] = off; now[5] = def; now[6] = oc ? MEM32(oc + 0xC) : 0; now[7] = dc ? MEM32(dc + 0xC) : 0; now[8] = dc ? MEM32(dc + 0x10) : 0;
    now[9] = MEM32(0xE601D4); now[10] = MEM32(0xE5FE68); now[11] = MEM32(0xE5FE6C); now[12] = MEM32(0xE600CC); now[13] = MEM32(0xE600C8);
    now[14] = off ? MEM32(off + 0x30) : 0; now[15] = def ? MEM32(def + 0x30) : 0;
    if (!memcmp(now, was, sizeof now) && swaps % 60) return;
    memcpy(was, now, sizeof now);
    fprintf(stderr, "[PRACTICE] %u st %u ev %X down %u mode %u off %X def %X play %X front %X cov %X type %u teams %X %X ai %u %u user %X %X clocks",
            swaps, now[0], now[1], now[2], now[3], now[4], now[5], now[6], now[7], now[8], now[9], now[10], now[11], now[12], now[13], now[14], now[15]);
    for (i = 0; i < 6; ++i) {
        const uint32_t c = MEM32(0xE6028C + 4 * i);
        fprintf(stderr, " %.1f/%X", c ? MEMF(c + 0x10) : 0.0, c ? MEM32(c + 0x18) : 0);
    }
    fprintf(stderr, "\n");
}

void sub_00077AE0(void); void sub_00077B20(void); void sub_00077200(void); void sub_000E33F0(void); void sub_0006E450(void);
void sub_000F3580(void); void sub_000C0960(void); void sub_000C09B0(void); void sub_000632D0(void); void sub_00077470(void);
void sub_000620B0(void); void sub_000620F0(void); void sub_00062100(void); void sub_0020B670(void); void sub_0020B820(void);
void sub_000E0660(void); void sub_000A2B60(void); void sub_0009FC30(void); void sub_0009FE20(void);
void sub_000F3DA0(void); void sub_000F3E90(void); void sub_000F3FC0(void); void sub_000F40F0(void);

/* The game's menus, and a match, are screens of one stack (README "Create plays in the game's menu"). */
#define PT_MENUS 0x00A84B18u
#define PT_MAIN  0x00515660u         /* MAIN MENU */
#define PT_GAME  0x004E7EC0u         /* a match or a scrimmage, loading included */
#define PT_STATE MEM32(0xE602B8)     /* 11 plays are chosen, 12 going to the line, 13 set, 14 the ball is in play, 18 over */
#define PT_BALL  0x00BE5B70u         /* the ball: x, height, z, wherever it is */

static uint32_t pt_team(const char *code)
{
    const int n = (int)cp_call(sub_000C0960, 0, 0);
    int i, k;
    for (i = 0; i < n; ++i) {
        const uint32_t t = cp_call(sub_000C09B0, i, 0), c = t ? MEM32(t + 0x108) : 0;
        for (k = 0; c && code[k] && MEM16(c + 2 * k) == (uint8_t)code[k]; ++k) ;
        if (c && !code[k] && !MEM16(c + 2 * k)) return t;
    }
    return 0;
}

static uint32_t pt_play(uint32_t team, int i) { return MEM32(team + 0x20) - 0x20 + 0x341C + 96 * i; }

/* May a scrimmage start from here? Not out of a match, a season or an online lobby: that would throw them away. */
static int pt_refused(uint32_t ctx)
{
    const uint32_t top = MEM32(ctx + 0x100);
    uint32_t i, main = 0;
    if (netplay_busy()) return NFL_TEST_MATCH;
    for (i = 0; i <= top && i < 32; ++i)
        if (MEM32(ctx + 8 * i) == PT_GAME && MEM32(0xE5FF80) > 2) return NFL_TEST_MATCH;
    for (i = 0; i <= top && i < 32; ++i) {
        const uint32_t menu = MEM32(ctx + 8 * i);
        if (menu == PT_MAIN) { main = 1; continue; }
        if (!main) continue;
        if (menu == PT_GAME) return NFL_TEST_STARTED;
        if (menu != 0x5015CC && menu != 0x529344 && menu != 0x501834 && menu != 0x5275F8 && menu != s_cp_teams && menu != s_cp_sides)
            return NFL_TEST_MENU;               /* (the ones that are fine: GAME MODES, PRACTICE and its two, CREATE PLAYS) */
    }
    return main ? NFL_TEST_STARTED : NFL_TEST_MENU;
}

static struct { int stage, frames, play, front, cover, formation[2], on; } s_pt;

/* The formation for a play (thiscall team; the play or the front, the coverage pushed). Many plays are in several
 * formations and the game takes any of them: in a test it is the designer's. */
void sub_0020A240(void)
{
    const uint32_t team = g_ecx, a = MEM32(g_esp + 4), b = MEM32(g_esp + 8);
    sub_0020A240_gen();
    if (s_pt.on && a && MEM32(0xE5FF80) == 1 && MEM32(0xE601D4) == 1) {
        const int def = team == MEM32(0xE60284);
        if (def ? a == pt_play(team, s_pt.front) && b == pt_play(team, s_pt.cover) : team == MEM32(0xE60280) && a == pt_play(team, s_pt.play))
            cp_call(sub_000E0660, MEM32(team + 0x20), s_pt.formation[def]);     /* (leaves it in eax) */
    }
}

/* Once a frame, outside of any drawing. */
static void pt_run(uint32_t ctx)
{
    NflDesignerLink *l = s_cp_link;
    if (!l) return;
    if (l->test != l->answered) {
        const long asked = l->test;
        int answer = pt_refused(ctx);
        const uint32_t own = pt_team(l->own), opp = pt_team(l->opp), off = l->test_side ? opp : own, def = l->test_side ? own : opp;
        if (!own || !opp || own == opp) answer = NFL_TEST_MENU;
        fprintf(stderr, "[TEST] %s %s against %s, plays %d %d %d: %s\n", l->own, l->test_side ? "defense" : "offense", l->opp, l->play, l->front, l->cover,
                answer == NFL_TEST_STARTED ? "starting" : "not from here");
        l->answer = answer;
        InterlockedExchange(&l->answered, asked);
        if (answer == NFL_TEST_STARTED) {
            const uint32_t pad = cp_call(sub_000F3580, ctx, 0);
            uint32_t i;
            s_pt.stage = 1;                     /* before the screens change: that draws frames */
            s_pt.frames = 0;
            s_pt.play = l->play; s_pt.front = l->front; s_pt.cover = l->cover;
            s_pt.formation[0] = l->formation[0]; s_pt.formation[1] = l->formation[1];
            s_pt.on = 1;
            cp_call(sub_000632D0, 0, 0);        /* the scrimmage settings as they come */
            MEM32(0xE601D4) = 1;                /* full scrimmage */
            cp_call(sub_000E33F0, 0, 0);
            MEM32(0xE600CC) = MEM32(0xE600C8) = 0;  /* the computer calls no plays */
            cp_call(sub_00077AE0, off, 0);      /* the first team has the ball */
            cp_call(sub_00077B20, def, 0);
            cp_call(sub_00077470, MEM32(own + 0x114), 0);   /* at home */
            for (i = 0; i < 4; ++i)
                cp_call(sub_00077200, i, i == pad ? 1 + (l->test_side != 0) : 0);
            cp_call(sub_0006E450, ctx, PT_MAIN);
            cp_call(sub_0006E390, ctx, PT_GAME);
        }
        return;
    }
    if (MEM32(ctx + 8 * MEM32(ctx + 0x100)) == PT_MAIN && !s_pt.stage) s_pt.on = 0;    /* the test is left */
    if (s_pt.stage == 1 && PT_STATE == 11 && MEM32(0xE60280) && MEM32(0xE60284) && ++s_pt.frames > 2) {
        const uint32_t off = MEM32(0xE60280), def = MEM32(0xE60284);
        s_pt.stage = 2;
        cp_call(sub_000620B0, pt_play(off, s_pt.play), 0);      /* a scrimmage's plays: used again after every play */
        cp_call(sub_000620F0, pt_play(def, s_pt.front), 0);
        cp_call(sub_00062100, pt_play(def, s_pt.cover), 0);
        cp_call(sub_0020B670, off, 0);
        PUSH32(g_esp, 0);
        cp_call(sub_0020B820, def, 0);
        cp_call(sub_0009FE20, def, 0);                          /* both teams to the line */
        cp_call(sub_000A2B60, off, 0);
        cp_call(sub_0009FC30, 0, 0);                            /* the play menu goes */
    } else if (s_pt.stage == 2 && (PT_STATE == 12 || PT_STATE == 13)) {
        MEMF(MEM32(0xE60294) + 0x10) = 40.0f;
        if (PT_STATE == 13) s_pt.stage = 0;
    }
}

static void np_run(uint32_t ctx);                /* netplay.inc */
/* Each kind of screen has its handler, told of every event: 6 = once a frame. */
static void pt_handler(recomp_func_t fn)
{
    const uint32_t ctx = g_ecx, ev = g_edx;
    fn();
    if (ev == 6 && ctx == PT_MENUS) {
        const uint32_t eax = g_eax;
        pt_run(ctx);
        np_run(ctx);
        g_eax = eax;
    }
}
static void pt_f3da0(void) { pt_handler(sub_000F3DA0); }
static void pt_f3e90(void) { pt_handler(sub_000F3E90); }
static void pt_f3fc0(void) { pt_handler(sub_000F3FC0); }
static void pt_f40f0(void) { pt_handler(sub_000F40F0); }
recomp_func_t play_test_lookup(uint32_t va)
{
    return va == 0xF3DA0 ? pt_f3da0 : va == 0xF3E90 ? pt_f3e90 : va == 0xF3FC0 ? pt_f3fc0 : va == 0xF40F0 ? pt_f40f0 : NULL;
}

/* Where everybody is, for the designer: from the swap. Feet from the ball's spot, as the playbooks count (x + = the
 * offence's left, y + = towards the defence); a player's fields: trace_spots. */
static void pt_watch(void)
{
    NflDesignerLink *l = s_cp_link;
    static uint32_t was;
    static long snaps;
    const uint32_t st = PT_STATE, g = MEM32(0xE602EC), off = MEM32(0xE60280), def = MEM32(0xE60284);
    uint32_t los;
    double dir;
    NflLive v;
    int side;

    if (!l) return;
    if (st == 14 && was != 14) ++snaps;
    was = st;
    memset(&v, 0, sizeof v);
    v.snap = snaps;
    los = off ? MEM32(off + 8) : 0;
    for (side = 0; side <= (int)MEM32(PT_MENUS + 0x100) && side < 32 && MEM32(PT_MENUS + 8 * side) != PT_GAME; ++side) ;
    if (netplay_busy()) los = 0;                                /* it would show the opponent's play */
    if (side > (int)MEM32(PT_MENUS + 0x100)) los = 0;           /* no game is on: what is there is the last one's */
    if (g && def && los && MEM32(los + 0xC) && st >= 12 && st <= 18) {
        v.state = (int)st;
        dir = MEMF(MEM32(los + 0xC) + 4) > 0 ? 1.0 : -1.0;
        v.spot_x = (float)(dir * MEMF(g + 0x10) / 30.48);
        v.clock = MEMF(MEM32(0xE60294) + 0x10);
        v.ball[0] = (float)(dir * (MEMF(PT_BALL) - MEMF(g + 0x10)) / 30.48);
        v.ball[1] = (float)(dir * (MEMF(PT_BALL + 8) - MEMF(g + 0x18)) / 30.48);
        v.ball[2] = (float)(MEMF(PT_BALL + 4) / 30.48);
        for (side = 0; side < 2; ++side) {
            uint32_t p = MEM32((side ? def : off) + 4);
            int n;
            for (n = 0; p && n < 40; p = MEM32(p + 0x34), ++n) {
                const uint32_t slot = MEM32(p + 0x2C) >> 16 & 255, m = MEM32(p + 0x18);
                if (MEM32(p + 0x48) || slot > 10 || !m) continue;
                v.on[side] |= 1 << slot;
                v.at[side][slot][0] = (float)(dir * (MEMF(m + 0x30) - MEMF(g + 0x10)) / 30.48);
                v.at[side][slot][1] = (float)(dir * (MEMF(m + 0x38) - MEMF(g + 0x18)) / 30.48);
            }
        }
    }
    l->live[l->frames & (NFL_LIVE_KEPT - 1)] = v;
    InterlockedIncrement(&l->frames);
}
