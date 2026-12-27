/* ESPN NFL 2K5 on our server instead of Xbox Live: what is this game's own. Xbox Live's library is ../live/live_xbox.inc, for every
 * game; at the end of this file is which of the game's functions are which of the library's. Then the game's own code where it
 * needs a change: news, errors, challenges, the way from a challenge to the match (netplay.inc). */
#define live_log np_log
#define LIVE_SEARCH_IDS {1, 2, 3, 4, 7, 8}
#define LIVE_SEARCH_SESSION 4
#define LIVE_LETTER_PORT 0xE4B
#include "live_xbox.inc"

const LiveGame live_game = {0x53450030u, "ESPN NFL 2K5", "NFL", "nfl2k5_online.key"};    /* the title id is default.xbe's */

#define LV_PEER      0x00BB8020u        /* the address of whom we play with */
#define LV_WAIT_FN   0x0014E4A5u        /* our function's address: padding between two functions of the game */

static void live_game_play(uint32_t play[3])   /* (in live_link.c's thread) */
{
    NlPlayer me;
    netplay_me(&me, s_lv.name, nfl_game_dir());
    s_np_me = me;
    play[0] = me.protocol;
    play[1] = me.game;
    play[2] = me.data;
}
static int live_game_playing(void) { return np_on() || s_np_live; }
static void live_game_named(const char *name)
{
    int k;
    for (k = 0; k < 16; ++k) s_np_me.name[k] = (uint8_t)name[k];
}
static void live_game_records(void)     /* the points a quarter, of both teams: who has won is made of them */
{
    int i;
    const uint32_t b[4] = {MEM32(0xB72A58), MEM32(0xB72A5C), MEM32(0xE5FE68), MEM32(0xE5FE6C)};
    for (i = 0; i < 4; ++i)
        if (b[i]) np_log("points %X: %u %u %u %u %u\n", b[i], MEM32(b[i] + 0x254), MEM32(b[i] + 0x258), MEM32(b[i] + 0x25C), MEM32(b[i] + 0x260), MEM32(b[i] + 0x264));
    np_log("result: ours %u, theirs %u; side %u; points %u, %u\n", MEM32(0xBB8050), MEM32(0xBB8054), MEM32(0xBB800C), MEM32(0xBB8058), MEM32(0xBB805C));
}

/* The latest news. The game had them as a file of ESPN's (0x2C29C0) and shows them on a page (0x5788D8, a list with a row a
 * line: 0x36B4F0). */
#define LV_PAPER 0x00C8C868u            /* room for 2498 letters; how many: */
#define LV_PAPER_LETTERS 0x00C8DBF0u
static void live_game_news(void) { MEM32(LV_PAPER_LETTERS) = lv_paper(LV_PAPER, 2498, 98, 2760); }
void sub_002C29C0(void)                 /* "Checking Latest News", on the way into Xbox Live */
{
    sub_002C29C0_gen();
    if (live_on()) live_game_news();
}

void sub_00127FE0(void)                 /* an error in words (ecx) */
{
    char text[256];
    if (!live_on() || g_ecx != LV_SAY_WRONG) { sub_00127FE0_gen(); return; }
    ll_explain(text, sizeof text);
    LV_DONE(lv_text(text), 0);
}

/* The game's own servers for news, leagues and rosters (ESPN's): there are none, and nothing is missing without them. */
void sub_0012B550(void) { if (!live_on()) { sub_0012B550_gen(); return; } MEM32(0xBB7F50) = 0; LV_DONE(1, 0); }
void sub_00299230(void) { if (!live_on()) { sub_00299230_gen(); return; } LV_DONE(1, 0); }
void sub_002A7420(void) { if (!live_on()) { sub_002A7420_gen(); return; } MEM32(0xC8AF58) = 1; RET(1); }

/* To the Xbox's own menu, to manage accounts and the network: that is the launcher here. */
static void lv_dashboard(void) { np_say("Your account is on the launcher's ONLINE page (Escape)."); }
void sub_0029A2E0(void) { if (!live_on()) { sub_0029A2E0_gen(); return; } lv_dashboard(); RET(0); }
void sub_0029B6D0(void) { if (!live_on()) { sub_0029B6D0_gen(); return; } lv_dashboard(); RET(0); }

/* The game's sockets (netplay.inc) while a server is there: the one for challenges goes through it (lv_tell, lv_told); the match
 * socket is quiet until there is a match; the others do not open. */
static int lv_socket(uint32_t s) { return s == LV_CHALLENGE || s == NP_SOCKET; }

/* ---- from a challenge to the match ---- */

static void live_wait(void)             /* under the box "Contacting ...": 1 = keep it */
{
    NlPlayer me;
    netplay_me_again(&me);
    g_eax = lv_meeting(!s_np.side, &me);
    RET(1);
}
recomp_func_t live_lookup(uint32_t va) { return va == LV_WAIT_FN ? live_wait : (recomp_func_t)0; }

void sub_0014E440(void);
static void lv_box(const char *text, uint32_t buttons, uint32_t wait)
{
    const uint32_t words = lv_text(text);
    PUSH32(g_esp, 0);
    PUSH32(g_esp, 0xFFFFFFFFu);
    PUSH32(g_esp, 0);
    PUSH32(g_esp, 0);
    PUSH32(g_esp, wait);
    PUSH32(g_esp, buttons);
    cp_call(sub_0014E440, 0xE3C040, words);
}

/* While "Sending Message." is shown: does it go on? The game takes the end of our failed task for "sent". 2 = failed: it says so. */
void sub_002C3330(void)
{
    if (!live_on()) { sub_002C3330_gen(); return; }
    MEM32(0xC8DEA4) = 2;
    cp_call(sub_002A3C10, MEM32(0xC8DEA8), 0);
    LV_DONE(0, 1);
}

/* XLaunchNewImage(which program, data): none = the console's own menu, to make an account, free memory and so on. Ours is
 * the launcher; for an account its ONLINE page. */
void xdk_XLaunchNewImageA(void)
{
    const uint32_t reason = LV_ARG(1) ? MEM32(LV_ARG(1)) : 0;
    if (LV_ARG(0)) { xdk_XLaunchNewImageA_gen(); return; }
    np_log("to the console's menu, reason %u\n", reason);
    nfl_to_launcher(reason >= 5);
}

/* The two are agreed (ecx: 0 = the one who was challenged, whose match it is): on to the match. */
void sub_00129780(void)
{
    const uint32_t side = g_ecx;
    const uint32_t with = MEM32(LV_PEER) >> 8;
    char name[16], text[512], why[256];
    int i;
    if (!live_on()) { sub_00129780_gen(); return; }
    for (i = 0; i < 15; ++i) name[i] = (char)MEM16(0xBB8028 + 2 * i);
    name[15] = 0;
    np_log("a match with %s, as side %u\n", name, side);
    s_np.side = (int)side;
    s_np_live = 1;
    lv_meet(with, 25000);
    snprintf(text, sizeof text, "Contacting %s.", name);
    lv_box(text, 0, LV_WAIT_FN);
    if (nl_state() != NL_AGREED) {
        nl_explain(why, sizeof why);
        np_log("no way to %s: state %d, %s\n", name, nl_state(), why);
        nl_close();
        s_np_live = 0;
        snprintf(text, sizeof text, "%s could not be reached. %s", name, nl_reason(NULL) == NL_NO_ANSWER ? "" : why);
        lv_box(text, 0x5042FC, 0);
        if (side) MEM32(0xC88A54) = 7;  /* "This game session is no longer available": and back to the menu */
        RET(0);
        return;
    }
    /* Level 4 is a player's own sliders, which the other side does not have: the usual level (np_agreement). */
    if ((MEM32(NP_AGREED + 0x190) >> 17 & 15) > 3) MEM32(NP_AGREED + 0x190) = (MEM32(NP_AGREED + 0x190) & ~(15u << 17)) | 1u << 17;
    if (getenv("NFL_LIVE_QUARTER"))     /* (tests; the same on both sides) */
        MEM32(NP_AGREED + 0x190) = (MEM32(NP_AGREED + 0x190) & ~0x1F00u) | (strtoul(getenv("NFL_LIVE_QUARTER"), NULL, 0) & 31) << 8;
    np_start((int)side, MEM32(0xBD7D9C));
    lv_session_shown(0);
    g_ecx = side;
    sub_00129780_gen();
}

/* It is over (np_leave): back in the online menus, where another one may follow. */
static void live_left(void) { lv_session_shown(1); }

/* ---- what there is no equivalent of ---- */

/* Voice: the game asks whether there is a headset, and there is none. The voice library is not started, and its functions,
 * which the game calls all the same, do nothing. */
void sub_0029E550(void) { if (!live_on()) { sub_0029E550_gen(); return; } LV_DONE(1, 0); }

/* ---- which function is which (behind those the generated code has a name for: where) ---- */

LIVE_FUNCTION(sub_00499D20, XOnlineTaskContinue)
LIVE_FUNCTION(sub_00499D2B, XOnlineTaskClose)
LIVE_FUNCTION(sub_00499D36, XOnlineGetUsers)
LIVE_FUNCTION(xdk_XOnlineLogon, XOnlineLogon)     /* 499D41 */
LIVE_FUNCTION(sub_00499D5B, XOnlineChangeLogonUsers)
LIVE_FUNCTION(sub_00499D71, XOnlineGetLogonUsers)
LIVE_FUNCTION(sub_004A284E, ServerTime)
LIVE_FUNCTION(xdk_XOnlineMatchSessionCreate, XOnlineMatchSessionCreate)     /* 499F1C */
LIVE_FUNCTION(xdk_XOnlineMatchSessionUpdate, XOnlineMatchSessionUpdate)     /* 499F2B */
LIVE_FUNCTION(sub_00499F5B, XOnlineMatchSessionGetInfo)
LIVE_FUNCTION(sub_00499F66, XOnlineMatchSessionDelete)
LIVE_FUNCTION(xdk_XOnlineMatchSearch, XOnlineMatchSearch)     /* 499FBD */
LIVE_FUNCTION(xdk_XOnlineMatchSearchGetResults, XOnlineMatchSearchGetResults)     /* 499FCC */
LIVE_FUNCTION(sub_00499FD7, XOnlineMatchSearchParse)
LIVE_FUNCTION(xdk_XOnlineMatchSearchResultsLen, XOnlineMatchSearchResultsLen)     /* 499FE2 */
LIVE_FUNCTION(sub_00484E84, XNetQosLookup)
LIVE_FUNCTION(sub_00484E0F, XNetXnAddrToInAddr)
LIVE_FUNCTION(sub_0049A069, OwnAddressAndKey)
LIVE_FUNCTION(sub_0049A0AC, XOnlineFriendsEnumerate)
LIVE_FUNCTION(sub_0049A0B7, XOnlineFriendsEnumerateFinish)
LIVE_FUNCTION(sub_0049A0C2, XOnlineFriendsGetLatest)
LIVE_FUNCTION(sub_0049A11A, XOnlineFriendsRemove)
LIVE_FUNCTION(sub_0049A125, XOnlineFriendsRequest)
LIVE_FUNCTION(sub_0049A194, XOnlineFriendsAnswerRequest)
LIVE_FUNCTION(sub_0049A152, XOnlineFriendsGameInvite)
LIVE_FUNCTION(sub_0049A173, XOnlineFriendsRevokeGameInvite)
LIVE_FUNCTION(sub_0049A19F, XOnlineFriendsAnswerGameInvite)
LIVE_FUNCTION(sub_0049A02F, XOnlineNotificationSetState)
LIVE_FUNCTION(sub_0049A053, XOnlineNotificationIsPending)
LIVE_FUNCTION(sub_0049A019, XOnlineTitleIdIsSameTitle)
LIVE_FUNCTION(sub_0049A10F, XOnlineFriendsGetTitleName)
LIVE_FUNCTION(sub_0049A1C0, XOnlineMutelistGet)
LIVE_FUNCTION(sub_004A4643, XOnlineStringVerifyGetResults)
LIVE_FUNCTION(sub_0049A32E, XOnlineStatRead)
LIVE_FUNCTION(sub_0049A339, XOnlineStatReadGetResult)
LIVE_FUNCTION(sub_004A68AF, XOnlineStatWrite)
LIVE_FUNCTION(sub_004A2F6C, XOnlineArbitrationReport)
LIVE_FUNCTION(sub_0049A348, XOnlineStatLeaderEnumerate)
LIVE_FUNCTION(sub_0049A357, XOnlineStatLeaderEnumerateGetResults)

LIVE_TASK(sub_0049A0A1, LT_START, 0, 1, 2)     /* XOnlineFriendsStartup */
LIVE_TASK(sub_0049A1CF, LT_START, 0, 1, 2)     /* whom we do not want to hear: there is no voice */
LIVE_TASK(sub_004A4946, LT_DONE, 1, 4, 5)     /* XOnlineStringVerify: are these words decent */
LIVE_TASK(sub_004A2F2D, LT_DONE, 1, 4, 5)     /* a ranked match begins */
LIVE_TASK(sub_004A2F3C, LT_DONE, 1, 3, 4)

LIVE_GIVES(sub_00499D50, 0x1510F0u, 1)     /* XOnlineLogonTaskGetResults: well */
LIVE_GIVES(sub_00499D7C, LV_E_FAIL, 2)     /* XOnlineGetServiceInfo */
LIVE_GIVES(sub_0049B5C6, 0, 1)
LIVE_GIVES(sub_004A077C, 0, 2)
LIVE_GIVES(sub_004A0787, 0, 1)
LIVE_GIVES(sub_00484EA0, 0, 1)
LIVE_GIVES(sub_00484E75, 0, 5)
LIVE_GIVES(sub_00484DF9, 0, 2)
LIVE_GIVES(sub_00484E04, 0, 1)
LIVE_GIVES(sub_0049A1AA, 0, 2)
LIVE_GIVES(sub_0049A1B5, 1, 1)     /* no invitation accepted in another game */
LIVE_GIVES(sub_0049A05E, 0, 3)
LIVE_GIVES(sub_0049A1DA, 0, 4)
LIVE_GIVES(sub_0049A1FC, 0, 4)
LIVE_GIVES(sub_0049A21E, 0, 8)

/* These fail: content download, messages, teams, the search for the game's own servers, voice. */
LIVE_GIVES(sub_00484E26, LV_E_FAIL, 4)
LIVE_GIVES(sub_00499E0B, LV_E_FAIL, 9)
LIVE_GIVES(sub_00499E38, LV_E_FAIL, 2)
LIVE_GIVES(sub_00499E85, LV_E_FAIL, 6)
LIVE_GIVES(sub_00499E94, LV_E_FAIL, 4)
LIVE_GIVES(sub_00499E9F, LV_E_FAIL, 2)
LIVE_GIVES(sub_00499EAA, LV_E_FAIL, 4)
LIVE_GIVES(sub_00499EFB, LV_E_FAIL, 4)
LIVE_GIVES(sub_0049A074, LV_E_FAIL, 7)
LIVE_GIVES(sub_0049C4A5, LV_E_FAIL, 4)
LIVE_GIVES(sub_0049C4B0, LV_E_FAIL, 1)
LIVE_GIVES(sub_0049CB3C, LV_E_FAIL, 1)
LIVE_GIVES(sub_0049CB47, LV_E_FAIL, 4)
LIVE_GIVES(sub_0049E055, LV_E_FAIL, 3)
LIVE_GIVES(sub_0049E060, LV_E_FAIL, 9)
LIVE_GIVES(sub_004A00B5, LV_E_FAIL, 6)
LIVE_GIVES(sub_004A00C4, LV_E_FAIL, 6)
LIVE_GIVES(sub_004A00D3, LV_E_FAIL, 4)
LIVE_GIVES(sub_004A00F8, LV_E_FAIL, 8)
LIVE_GIVES(sub_004A0122, LV_E_FAIL, 1)
LIVE_GIVES(sub_004A012D, LV_E_FAIL, 5)
LIVE_GIVES(sub_004A0147, LV_E_FAIL, 2)
LIVE_GIVES(sub_004A18D6, LV_E_FAIL, 3)
LIVE_GIVES(sub_004A18E1, LV_E_FAIL, 3)
LIVE_GIVES(sub_004A18FB, LV_E_FAIL, 3)
LIVE_GIVES(sub_004A1906, LV_E_FAIL, 6)
LIVE_GIVES(sub_004A1B5B, LV_E_FAIL, 6)
LIVE_GIVES(sub_004A405B, LV_E_FAIL, 10)
LIVE_GIVES(sub_004A406A, LV_E_FAIL, 5)
LIVE_GIVES(sub_0037BC51, LV_E_FAIL, 2)
LIVE_GIVES(sub_0037BC56, LV_E_FAIL, 3)
LIVE_GIVES(sub_0037BC5B, LV_E_FAIL, 3)
LIVE_GIVES(sub_0037BC60, LV_E_FAIL, 3)
LIVE_GIVES(sub_0037BC65, LV_E_FAIL, 3)
LIVE_GIVES(sub_0037BC6A, LV_E_FAIL, 4)
LIVE_GIVES(sub_0037BC86, LV_E_FAIL, 4)
LIVE_GIVES(sub_0037BCA7, LV_E_FAIL, 6)
LIVE_GIVES(sub_0037BCCB, LV_E_FAIL, 4)
LIVE_GIVES(sub_0037BD2B, LV_E_FAIL, 6)
LIVE_GIVES(sub_0037BD5E, LV_E_FAIL, 5)
LIVE_GIVES(sub_0037BD67, LV_E_FAIL, 5)
LIVE_GIVES(sub_0037BD70, LV_E_FAIL, 2)
LIVE_GIVES(sub_0037BE04, LV_E_FAIL, 1)
