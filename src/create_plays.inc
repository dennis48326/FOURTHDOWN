/* CREATE PLAYS: a row of our own in the game's GAME MODES menu, below TOURNAMENT -> the game's team list -> OFFENSE /
 * DEFENSE -> the play designer in a window of its own (this executable again with --play-designer, launcher.cpp
 * nfl_designer_run) while the game goes on. Format of the game's menus: README "Create plays in the game's menu".
 * Built once in guest memory from the game's own tables, before the game draws a menu; nothing on disc is touched.
 * NFL_NO_CREATE_PLAYS=1 leaves the menu as it was. */
#define CP_FN 0x001425A4u            /* our functions' addresses: padding between two functions of the game */
#define CP_MODES_ROWS 0x005015DCu    /* GAME MODES' row table pointer */
#define CP_MODES_OLD 0x00501460u     /* the game's own table */
#define CP_ROW 0x34u
enum { CP_FN_TEAM_MOVED, CP_FN_TEAM_CHOSEN, CP_FN_SIDE, CP_FN_COUNT };

void sub_0006E390(void); void sub_000F3250(void); void sub_0014D390(void); void sub_0031EF00(void); void sub_0031EF10(void);

static uint32_t s_cp_page, s_cp_teams, s_cp_sides, s_cp_side_rows, s_cp_side_title;
static char s_cp_team[8];
static HANDLE s_cp_child;
static DWORD s_cp_child_pid;
static NflDesignerLink *s_cp_link;

/* Calls a function of the game: arguments in ecx / edx (+ pushed ones), which it pops itself. */
static uint32_t cp_call(void (*fn)(void), uint32_t ecx, uint32_t edx)
{
    g_ecx = ecx;
    g_edx = edx;
    PUSH32(g_esp, 0);
    fn();
    return g_eax;
}

static void cp_open_designer(int side)
{
    WCHAR exe[MAX_PATH], cmd[MAX_PATH + 64];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;

    if (!s_cp_link) {
        char name[64];
        HANDLE map;
        snprintf(name, sizeof name, NFL_DESIGNER_LINK, (unsigned long)GetCurrentProcessId());
        map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof *s_cp_link, name);
        s_cp_link = map ? MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof *s_cp_link) : NULL;
        if (!s_cp_link) {
            fprintf(stderr, "[CREATE PLAYS] no shared memory (%lu)\n", GetLastError());
            return;
        }
    }
    memcpy(s_cp_link->team, s_cp_team, sizeof s_cp_team);
    s_cp_link->side = side;
    InterlockedIncrement(&s_cp_link->request);
    if (s_cp_child) {
        if (WaitForSingleObject(s_cp_child, 0) == WAIT_TIMEOUT) {
            AllowSetForegroundWindow(s_cp_child_pid);   /* it is open: it changes over and comes to the front */
            fprintf(stderr, "[CREATE PLAYS] %s %s: the open window\n", s_cp_team, side ? "defense" : "offense");
            return;
        }
        CloseHandle(s_cp_child);
        s_cp_child = NULL;
    }
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf_s(cmd, MAX_PATH + 64, L"\"%s\" --play-designer=%lu", exe, GetCurrentProcessId());
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "[CREATE PLAYS] could not start %ls (%lu)\n", exe, GetLastError());
        return;
    }
    CloseHandle(pi.hThread);
    s_cp_child = pi.hProcess;
    s_cp_child_pid = pi.dwProcessId;
    AllowSetForegroundWindow(s_cp_child_pid);
    fprintf(stderr, "[CREATE PLAYS] %s %s: designer started\n", s_cp_team, side ? "defense" : "offense");
}

/* The team list: another row is chosen. As the game's own "Favorite Team" list does (002C25F0: the helmets), without
 * making it the player's favorite. */
static void cp_team_moved(void)
{
    const uint32_t ctx = g_ecx;
    uint32_t team;
    cp_call(sub_0031EF00, ctx, g_edx);
    team = cp_call(sub_000F3250, ctx, 0);
    PUSH32(g_esp, 0);
    PUSH32(g_esp, 0);
    cp_call(sub_0031EF10, team, 0);
    g_esp += 4;
}

/* A or Start on a team: on to OFFENSE / DEFENSE, titled with the team's name. */
static void cp_team_chosen(void)
{
    const uint32_t ctx = g_ecx, team = cp_call(sub_000F3250, ctx, 0);
    const uint32_t code = team ? MEM32(team + 0x108) : 0;
    char name[8] = "";
    int i;
    for (i = 0; code && i < 7 && MEM16(code + 2 * i); ++i)
        name[i] = (char)MEM16(code + 2 * i);
    if (nfl_designer_team(name)) {
        const char *nick = nfl_designer_team(name);
        memcpy(s_cp_team, name, sizeof s_cp_team);
        for (i = 0; i < 20 && nick[i]; ++i)
            MEM16(s_cp_side_title + 2 * i) = (uint8_t)nick[i];
        for (nick = " Plays"; *nick; ++nick, ++i)
            MEM16(s_cp_side_title + 2 * i) = (uint8_t)*nick;
        MEM16(s_cp_side_title + 2 * i) = 0;
        cp_call(sub_0014D390, 0xE7FD70, 0);             /* the menus' "chosen" sound */
        cp_call(sub_0006E390, ctx, s_cp_sides);         /* opens the next menu */
    } else {
        fprintf(stderr, "[CREATE PLAYS] team \"%s\" has no playbook of its own\n", name);
    }
    g_esp += 4;
}

static void cp_side(void)
{
    const uint32_t row = MEM32(g_edx + 4);
    cp_open_designer(row >= s_cp_side_rows + CP_ROW);
    g_esp += 4;
}

static recomp_func_t const s_cp_fns[CP_FN_COUNT] = {cp_team_moved, cp_team_chosen, cp_side};

recomp_func_t create_plays_lookup(uint32_t va) { return s_cp_fns[va - CP_FN]; }

static uint32_t s_cp_put;
static uint32_t cp_room(uint32_t bytes)
{
    const uint32_t at = s_cp_put;
    s_cp_put += (bytes + 15) & ~15u;
    memset((void *)XBOX_PTR(at), 0, bytes);
    return at;
}
static uint32_t cp_copy(uint32_t from, uint32_t bytes)
{
    const uint32_t at = cp_room(bytes);
    memcpy((void *)XBOX_PTR(at), (const void *)XBOX_PTR(from), bytes);
    return at;
}
static uint32_t cp_text(const char *s)
{
    const uint32_t at = cp_room(2 * (uint32_t)strlen(s) + 2);
    uint32_t i;
    for (i = 0; s[i]; ++i)
        MEM16(at + 2 * i) = (uint8_t)s[i];
    return at;
}
/* What a menu does on one event: one step that calls fn(menu). */
static uint32_t cp_step(uint32_t fn)
{
    const uint32_t at = cp_room(0x48);
    MEM32(at) = 1;
    MEM32(at + 4) = fn;
    return at;
}

/* page: guest memory of ours, at least 0x800 bytes. */
static void create_plays_init(uint32_t page)
{
    const char *off = getenv("NFL_NO_CREATE_PLAYS");
    const uint32_t old = CP_MODES_OLD;
    uint32_t rows, n = 0, ev, list, spec;

    if (off && *off && *off != '0')
        return;
    while (n < 12 && MEM32(old + n * CP_ROW) != 3)
        ++n;
    if (n != 6 || MEM32(old + 5 * CP_ROW + 4) != 0xE7D64C || MEM32(0x5225E8) != 0xE9AC18) {
        fprintf(stderr, "[CREATE PLAYS] not the menus of this game: left alone\n");
        return;
    }
    s_cp_put = s_cp_page = page;

    /* OFFENSE / DEFENSE: GAME MODES' menu with other rows (type 9 = calls +0x28) */
    s_cp_side_title = cp_room(64);
    s_cp_side_rows = cp_room(3 * CP_ROW);
    MEM32(s_cp_side_rows) = MEM32(s_cp_side_rows + CP_ROW) = 9;
    MEM32(s_cp_side_rows + 4) = cp_text("Offense");
    MEM32(s_cp_side_rows + CP_ROW + 4) = cp_text("Defense");
    MEM32(s_cp_side_rows + 0x28) = MEM32(s_cp_side_rows + CP_ROW + 0x28) = CP_FN + CP_FN_SIDE;
    MEM32(s_cp_side_rows + 2 * CP_ROW) = 3;
    s_cp_sides = cp_copy(0x5015CC, 0x2C);
    MEM32(s_cp_sides) = s_cp_side_title;
    MEM32(s_cp_sides + 0x10) = s_cp_side_rows;

    /* the team list: "Favorite Team" with other events and headings */
    s_cp_teams = cp_copy(0x5225E8, 0x30);
    MEM32(s_cp_teams) = cp_text("Create Plays");
    MEM32(s_cp_teams + 0x28) |= 0x10;                   /* B goes back */
    ev = cp_room(7 * 8);
    MEM32(ev + 0) = 3;  MEM32(ev + 4) = cp_step(0x2C2630);
    MEM32(ev + 8) = 6;  MEM32(ev + 12) = cp_step(CP_FN + CP_FN_TEAM_MOVED);
    MEM32(ev + 16) = 8; MEM32(ev + 20) = cp_step(0x2C2620);
    MEM32(ev + 24) = 11; MEM32(ev + 28) = cp_step(CP_FN + CP_FN_TEAM_CHOSEN);
    MEM32(ev + 32) = 12; MEM32(ev + 36) = MEM32(ev + 28);
    MEM32(ev + 40) = 2; MEM32(ev + 44) = cp_step(0x31EED0);  /* left: the helmets go */
    MEM32(s_cp_teams + 4) = ev;
    spec = cp_copy(0x522328, 0x100);
    MEM32(spec + 0x20) = cp_text("Select A Team");
    list = cp_copy(0x5225C0, 0x28);
    MEM32(list) = spec;
    MEM32(s_cp_teams + 0x14) = list;

    /* GAME MODES: its six rows, ours, the end */
    rows = cp_room((n + 2) * CP_ROW);
    memcpy((void *)XBOX_PTR(rows), (const void *)XBOX_PTR(old), n * CP_ROW);
    memcpy((void *)XBOX_PTR(rows + (n + 1) * CP_ROW), (const void *)XBOX_PTR(old + n * CP_ROW), CP_ROW);
    MEM32(rows + n * CP_ROW + 4) = cp_text("Create Plays");
    MEM32(rows + n * CP_ROW + 8) = s_cp_teams;
    MEM32(CP_MODES_ROWS) = rows;
    fprintf(stderr, "[CREATE PLAYS] in the menu (%u bytes at %08X)\n", s_cp_put - page, page);
}
