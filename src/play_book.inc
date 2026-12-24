/* NFL_PLAY_BOOK=<file>: a playbook of the player's own in place of the game's (<team>-pb.iff, 78768 bytes, read
 * from the archive as it is on the disc), exchanged in memory as the game reads it. The game's own files are not
 * touched. NFL_PLAY_BOOK=ini (the launcher sets it): the books in use in nfl2k5.ini, each for its own team. A file of the play designer ends with 32 more bytes {"NFLB", version, CRC-32 of the original's body,
 * team} (and 548 more when plays were added or removed, for the designer): it replaces that team's
 * book only, or every team's with NFL_PLAY_BOOK_ALL=1. A plain 78768-byte file
 * replaces every team's. The game's three books that are no team's (PRACTICE for the tutorials, whose plays the
 * game looks up by name, reference and Editor) are never replaced. Format: README "Playbooks"; play_library.hpp. */
#define PLAY_BOOK_BYTES 78768u
#define PLAY_BOOK_TRAILER 32u
#define PLAY_BOOK_SLOTS 548u
#define PLAY_BOOK_NAME (0x10860u - 32u)  /* the book's own name, after the file header */
extern void (*g_xbox_read_data_hook)(uint32_t buffer_va, uint32_t got);
static void (*s_play_prev_hook)(uint32_t, uint32_t);
static char s_play_file[1200];       /* NFL_PLAY_BOOK: one file, or "ini" = those in use in nfl2k5.ini */
static int s_play_all;

static uint32_t play_book_crc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = ~0u, i;
    int k;
    for (i = 0; i < n; ++i)
        for (c ^= p[i], k = 0; k < 8; ++k)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    return ~c;
}

/* One of the player's books; *crc = the original's it was made from, 0 = a plain file. NULL when it is none. */
static uint8_t *play_book_load(const char *path, uint32_t *crc)
{
    const uint32_t with = PLAY_BOOK_BYTES + PLAY_BOOK_TRAILER, most = with + PLAY_BOOK_SLOTS;
    uint8_t *b = malloc(most + 1);
    FILE *f = b ? fopen(path, "rb") : NULL;
    size_t n = f ? fread(b, 1, most + 1, f) : 0;
    if (f)
        fclose(f);
    if (!(n == PLAY_BOOK_BYTES || ((n == with || n == most) && !memcmp(b + PLAY_BOOK_BYTES, "NFLB", 4))) ||
        memcmp(b, "PLAY\x90\x33\x01\x00\x90\x33\x01\x00", 12)) {
        fprintf(stderr, "[PLAYBOOK] %s is not a playbook: ignored\n", path);
        free(b);
        return NULL;
    }
    *crc = 0;
    if (n > PLAY_BOOK_BYTES)
        memcpy(crc, b + PLAY_BOOK_BYTES + 8, 4);
    return b;
}

/* The book for a team: the one made from its own, else (every team) the first one. The files are read anew each time,
 * so what the designer saved while the game runs is in the next game or practice. */
static uint8_t *play_book_for(uint32_t crc, char *name, int size)
{
    uint8_t *first = NULL, *b;
    uint32_t of;
    int i, all = s_play_all;
    NflSettings s;
    if (!strcmp(s_play_file, "ini")) {
        nfl_settings_load(&s);
        all = s.playbook_all;
        for (i = 0; i < 40; ++i) {
            char path[1200];
            nfl_settings_playbook(&s, i, path, (int)sizeof path);
            if (!path[0])
                break;
            b = play_book_load(path, &of);
            if (b && of == crc) {
                free(first);
                snprintf(name, size, "%s", path);
                return b;
            }
            if (b && all && !first) {
                first = b;
                snprintf(name, size, "%s", path);
            } else {
                free(b);
            }
        }
        return first;
    }
    snprintf(name, size, "%s", s_play_file);
    b = play_book_load(s_play_file, &of);
    if (b && of && of != crc && !all) {
        free(b);
        b = NULL;
    }
    return b;
}

int netplay_busy(void);                 /* netplay.inc */
static void play_book_read(uint32_t va, uint32_t got)
{
    if (s_play_prev_hook)
        s_play_prev_hook(va, got);
    /* The game reads the 32-byte file header, then the rest in one piece. */
    if (got == PLAY_BOOK_BYTES - 32 && MEM32(va + 0x0C) == 0x59414C50u /* "PLAY" */ &&
        MEM32(va + 0x10) == 0x11u && MEM32(va + 0x20) == 0x006C0070u /* "plb" */) {
        const uint32_t own = MEM32(va + PLAY_BOOK_NAME), own2 = MEM32(va + PLAY_BOOK_NAME + 4);
        char name[1200] = "";
        uint8_t *b;
        if ((own == 0x00520050u && own2 == 0x00430041u) || (own == 0x00650072u && own2 == 0x00650066u) ||
            (own == 0x00640045u && own2 == 0x00740069u)) {  /* "PRAC", "refe", "Edit" */
            fprintf(stderr, "[PLAYBOOK] %08X: no team's book, kept\n", va);
            return;
        }
        if (netplay_busy()) {                       /* both players with the game's own */
            fprintf(stderr, "[PLAYBOOK] %08X: an online match, kept\n", va);
            return;
        }
        b = play_book_for(play_book_crc32((const uint8_t *)XBOX_PTR(va), got), name, (int)sizeof name);
        if (!b) {
            fprintf(stderr, "[PLAYBOOK] %08X: the game's own, kept\n", va);
            return;
        }
        memcpy((void *)XBOX_PTR(va), b + 32, PLAY_BOOK_BYTES - 32);
        free(b);
        fprintf(stderr, "[PLAYBOOK] %08X: replaced (%s)\n", va, name);
    }
}

static void play_book_init(void)
{
    const char *path = getenv("NFL_PLAY_BOOK"), *all = getenv("NFL_PLAY_BOOK_ALL");
    if (!path || !*path)
        return;
    snprintf(s_play_file, sizeof s_play_file, "%s", path);
    s_play_all = all && *all && *all != '0';
    s_play_prev_hook = g_xbox_read_data_hook;
    g_xbox_read_data_hook = play_book_read;
    fprintf(stderr, "[PLAYBOOK] using %s\n", path);
}

/* NFL_TRACE_SPOTS=1: where everybody stands once lined up (each second before the snap) and at the snap: slot:x,y in
 * feet from the ball (002EC + 0x10), y + = towards the defence, x + = the offence's left, as in the playbooks; the
 * letter is the look (motion) he is in, see play_library.hpp. Also twice a second in play, and at the snap the plays
 * called (team + 0xC -> +0xC offence / front, +0x10 coverage): number, plays in the book, name. */
static void trace_plays(uint32_t swaps, uint32_t team, int side)
{
    const uint32_t book = MEM32(team + 0x20), table = book - 0x20 + 0x341C, call = MEM32(team + 0xC);
    uint32_t o, i;
    if (!book || !call) return;
    for (o = 0x0C; o <= 0x10; o += 4) {
        const uint32_t v = MEM32(call + o);
        if (v >= table && v < table + 270 * 96 && (v - table) % 96 == 0) {
            const uint32_t name = MEM32(v), at = name < 0x20000 ? v + name - 1 : name;
            fprintf(stderr, "[PLAYS] swap %u %s play %u of %u ", swaps, side ? "def" : "off", (v - table) / 96, MEM32(book + 0x38));
            for (i = 0; i < 40 && MEM16(at + 2 * i); ++i) fputc(MEM16(at + 2 * i) & 127, stderr);
            fprintf(stderr, "\n");
        }
    }
}

static void trace_spots(uint32_t swaps)
{
    static int on = -1;
    static uint32_t was;
    const uint32_t st = MEM32(0xE602B8), g = MEM32(0xE602EC);
    int side, n;
    if (on < 0) on = getenv("NFL_TRACE_SPOTS") != NULL;
    if (!on) return;
    if (g && ((st == 14 && was != 14) || ((st == 12 || st == 13) && swaps % 60 == 0) || (st == 14 && swaps % 30 == 0))) {
        for (side = 0; side < 2; ++side) {
            const uint32_t team = MEM32(side ? 0xE60284 : 0xE60280);
            uint32_t p = team ? MEM32(team + 4) : 0;
            if (team && st == 14 && was != 14) trace_plays(swaps, team, side);
            const uint32_t los = team ? MEM32(MEM32(0xE60280) + 8) : 0;
            const double dir = los && MEMF(MEM32(los + 0xC) + 4) > 0 ? 1.0 : -1.0;
            fprintf(stderr, "[SPOTS] swap %u state %u %s:", swaps, st, side ? "def" : "off");
            for (n = 0; p && n < 40; p = MEM32(p + 0x34), ++n) {
                const uint32_t slot = MEM32(p + 0x2C) >> 16 & 255, m = MEM32(p + 0x18), d = MEM32(p + 0x20);
                if (MEM32(p + 0x48) || slot > 10 || !m || !d) continue;
                fprintf(stderr, " %u%s:%.0f,%.0f", slot, (const char *[]){"", "a", "b", "?"}[MEM32(d + 0x420) >> 6 & 3],
                        dir * (MEMF(m + 0x30) - MEMF(g + 0x10)) / 30.48, dir * (MEMF(m + 0x38) - MEMF(g + 0x18)) / 30.48);
            }
            fprintf(stderr, "\n");
        }
    }
    was = st;
}

/* NFL_TRACE_MAN=1: who covers whom, each time it changes (once a frame, from the swap); 2: also how far off his man
 * each one is, twice a second while the ball is in play. A player: +0x18 his
 * matrix (x at +0x30, z at +0x38), +0x20 his play data, +0x2C position, +0x2E slot 0-10, +0x34 / +0x48 the list;
 * the play data's ring at +0x490 (4 x 0x30, next free at +0xC0) holds the man he covers: entry kind 1, +0x10. */
static void trace_man(uint32_t swaps)
{
    static int on = -1;
    static uint32_t last[11];
    uint32_t off, def, p, now[11] = {0}, self[11] = {0}, i;
    int n = 0;
    if (on < 0) on = getenv("NFL_TRACE_MAN") ? atoi(getenv("NFL_TRACE_MAN")) : 0;
    if (!on) return;
    off = MEM32(0xE60280); def = MEM32(0xE60284);
    if (!off || !def) return;
    for (p = MEM32(def + 4); p && n++ < 40; p = MEM32(p + 0x34)) {
        const uint32_t slot = MEM32(p + 0x2C) >> 16 & 255, data = MEM32(p + 0x20);
        if (MEM32(p + 0x48) || slot > 10 || !data) continue;
        self[slot] = p;
        for (i = 0; i < 4; ++i)
            if (MEM32(data + 0x490 + i * 0x30) == 1) now[slot] = MEM32(data + 0x490 + i * 0x30 + 0x10);
    }
    if (on > 1 && MEM32(0xE602B8) == 14 && swaps % 30 == 0) {
        fprintf(stderr, "[MAN] swap %u, feet off:", swaps);
        for (i = 0; i < 11; ++i)
            if (now[i] && MEM32(now[i] + 0x18) && MEM32(self[i] + 0x18)) {
                const uint32_t a = MEM32(now[i] + 0x18), b = MEM32(self[i] + 0x18);
                const double dx = MEMF(a + 0x30) - MEMF(b + 0x30), dz = MEMF(a + 0x38) - MEMF(b + 0x38);
                fprintf(stderr, "  %u>%u %.0f", i, MEM32(now[i] + 0x2C) >> 16 & 255, sqrt(dx * dx + dz * dz) / 30.48);
            }
        fprintf(stderr, "\n");
    }
    if (!memcmp(now, last, sizeof now)) return;
    memcpy(last, now, sizeof now);
    fprintf(stderr, "[MAN] swap %u, state %u:", swaps, MEM32(0xE602B8));
    for (i = 0; i < 11; ++i)
        if (now[i]) {
            const uint32_t m = MEM32(now[i] + 0x18), w = MEM32(now[i] + 0x2C);
            fprintf(stderr, "  %u>%u(%u at %.0f)", i, w >> 16 & 255, w & 255, m ? MEMF(m + 0x30) / 30.48 : 0.0);
        }
    fprintf(stderr, "\n");
}
