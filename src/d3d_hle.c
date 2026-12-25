/*
 * ESPN NFL 2K5 -- the game's Direct3D, replaced at its boundary.
 *
 * The game statically links XDK 5849's D3D8 (section D3D, 0x420120-0x44318C)
 * but uses only 16 of its entry points, all from one small module at
 * 0x33B30-0x34270 (XbSymbolDatabase names them; see analysis/xbsymbols.txt).
 * It draws by writing NV2A GPU commands itself:
 *
 *   sub_00034130: BeginPush(8); JUMP to the game's own command buffer; patch
 *                 that buffer's last slot with a JUMP back here; one method;
 *                 EndPush; KickPushBuffer.
 *
 * So the replacements here own a small command ring in contiguous guest
 * memory (BeginPush hands out space in it), and EndPush walks what was
 * written -- following the game's jump out and back -- through the toolkit's
 * NV2A executor, whose decoded draws go to the Direct3D 11 back end
 * (gfx_d3d11.c). Clear and Swap go to the back end directly; CreateDevice
 * sends the surface setup XDK D3D would have sent.
 *
 * Every replacement is stdcall: arguments at g_esp+4.., return value in
 * g_eax, and it pops its return address plus its arguments (RET(n)).
 * recomp --exclude-manual skips generating these bodies (it scans this file
 * for sub_ definitions).
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <windows.h>

#include "recomp/gen/recomp_types.h"
#include "gfx_d3d11.h"
#include "launcher.h"

extern uint32_t xbox_ContiguousAlloc(uint32_t size, uint32_t alignment);
extern int xbox_ContiguousFree(uint32_t va);
extern int  xbox_worker_stack_alloc(void);
extern uint32_t xbox_AllocThreadTib(void);
extern RECOMP_TLS uint32_t g_fs_base;
#include "xbox_memory_layout.h"     /* XBOX_WORKER_STACK_TOP */
extern void nv2a_pb_scan_segment(uint32_t start_va, uint32_t end_va);
extern void nv2a_pb_exec_span(int begin);
extern void nv2a_pb_exec_counters(uint32_t out[3]);
extern void nv2a_pb_exec_phase_ms(double out[8]);
extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
extern void nv2a_pb_exec_drain(void);

#define ARG(n)  MEM32(g_esp + 4u + 4u * (n))
#define RET(n)  (g_esp += 4u + 4u * (n))

/* The NV2A sees physical addresses; the executor reads them through the
 * contiguous window at 0x80000000. */
#define PHYS(va)   ((uint32_t)(va) & 0x0FFFFFFFu)
#define WINDOW(pa) (0x80000000u | ((uint32_t)(pa) & 0x0FFFFFFFu))

static int s_trace = -1;
static int trace(void)
{
    if (s_trace < 0) {
        const char *e = getenv("NFL_TRACE_D3D");
        s_trace = e && *e && *e != '0';
    }
    return s_trace;
}
#define TRACE(...) do { if (trace()) { fprintf(stderr, __VA_ARGS__); fflush(stderr); } } while (0)

/* ── Device state ──────────────────────────────────────────────────────── */

#define RING_BLOCK   (1u << 20)        /* the game asks for 64 KB; room to spare */
#define RING_BYTES   (RING_BLOCK - 0x1000u) /* its last page holds our menus (create_plays.inc) */
#define DEVICE_BYTES 0x2000u

static uint32_t s_ring;          /* guest VA of the ring */
static uint32_t s_ring_put;      /* next free byte (guest VA) */
static uint32_t s_push_start;    /* the open BeginPush, guest VA (0: none) */
static uint32_t s_device;        /* the guest block handed back as the device */
static uint32_t s_vblank_cb;     /* SetVerticalBlankCallback, guest VA */
extern void xbox_WakeDelayedThreads(void);   /* kernel_thread.c */
static uint32_t s_gamma_flags;
static uint8_t  s_gamma[3 * 256];
static uint32_t s_width = 640, s_height = 480;
static uint32_t s_surf_w, s_surf_h;   /* size the surfaces were made for */
static uint32_t s_color_va, s_zeta_va;
/* The buffers Swap rotates (D3DPRESENT_PARAMETERS.BufferSurfaces[]), as at
 * CreateDevice; s_color_now (GPU thread) = the one being drawn into. */
static uint32_t s_buffers[3];
static uint32_t s_nbuffers, s_color_now;
static uint32_t s_pitch, s_zpitch;  /* bytes per row of each */
static int s_own_surfaces;          /* colour / zeta allocated here, not supplied by the game */
static LARGE_INTEGER s_t0, s_freq;

static uint32_t vblank_count(void)
{
    LARGE_INTEGER now;
    if (!s_freq.QuadPart) {
        QueryPerformanceFrequency(&s_freq);
        QueryPerformanceCounter(&s_t0);
    }
    QueryPerformanceCounter(&now);
    return (uint32_t)((now.QuadPart - s_t0.QuadPart) * 60 / s_freq.QuadPart);
}

/* The surface methods XDK D3D's device init and SetRenderTarget send. The
 * game never sends them itself, and the executor needs them to know what a
 * batch draws into (and the CPU rasteriser where to write). */
static void send_surface_setup(void)
{
    uint32_t pitch = s_pitch ? s_pitch : s_width * 4;
    uint32_t zpitch = s_zpitch ? s_zpitch : pitch;
    nv2a_pb_exec_method(0, 0x0200, s_width << 16);        /* SURFACE_CLIP_HORIZONTAL */
    nv2a_pb_exec_method(0, 0x0204, s_height << 16);       /* SURFACE_CLIP_VERTICAL */
    /* colour A8R8G8B8 (8), zeta Z24S8 (2 << 4), pitch layout (1 << 8) */
    nv2a_pb_exec_method(0, 0x0208, 0x8u | (2u << 4) | (1u << 8));
    nv2a_pb_exec_method(0, 0x020C, pitch | (zpitch << 16)); /* SURFACE_PITCH */
    nv2a_pb_exec_method(0, 0x0210, PHYS(s_buffers[s_color_now])); /* SURFACE_COLOR_OFFSET */
    nv2a_pb_exec_method(0, 0x0214, PHYS(s_zeta_va));      /* SURFACE_ZETA_OFFSET */
}

/* Swap's other half, on the GPU thread after the picture is shown (0x424640):
 * the buffers rotate, the last one becoming the next frame's target. The game
 * keeps the same rotation itself (0x28D90) and reads the previous frame from
 * its buffer for the stadium's video screen: with one buffer modelled, every
 * other frame read memory nothing had drawn into and the screen flickered. */
static void rotate_buffers(void)
{
    if (s_nbuffers < 2)
        return;
    s_color_now = (s_color_now + s_nbuffers - 1) % s_nbuffers;
    gfx_set_display_surface(s_buffers[s_color_now]);
    nv2a_pb_exec_method(0, 0x0210, PHYS(s_buffers[s_color_now]));
}

static void start_vblank_thread(void);
static int swmethod_hook(uint32_t param, const uint32_t *regs);
extern void nv2a_pb_set_swmethod_hook(int (*hook)(uint32_t param, const uint32_t *regs));

/* ── Walking a closed push ─────────────────────────────────────────────── */

/* Run [start, end) of the ring. The stock walker stops at a top-level JUMP
 * (on hardware that is the ring wrapping); this game jumps out to its own
 * buffer and back, so follow jumps here and hand each straight run to the
 * executor, which itself follows CALLs. Ends when the walk is back at end. */
/* NFL_PB_DUMP=<n>: list the n-th span's commands (from 1). */
static int pb_dump_this(void)
{
    static LONG spans;
    static int want = -1;
    if (want < 0) {
        const char *e = getenv("NFL_PB_DUMP");
        want = e ? atoi(e) : 0;
    }
    return want && InterlockedIncrement(&spans) == want;
}

static void run_span(uint32_t start, uint32_t end)
{
    uint32_t va = WINDOW(start), stop = WINDOW(end), piece = va;
    uint32_t words = 0, jumps = 0;
    int dump = pb_dump_this();

    while (va != stop) {
        uint32_t w = MEM32(va);
        if (dump) {
            if ((w & 0x00030003u) == 0u) {
                uint32_t n = (w >> 18) & 0x7FFu, k;
                fprintf(stderr, "[PB] %08X %s subch %u method %04X x%u:", va,
                        (w & 0x40000000u) ? "NI" : "  ", (w >> 13) & 7u, w & 0x1FFCu, n);
                for (k = 0; k < n && k < 8; k++)
                    fprintf(stderr, " %08X", MEM32(va + 4 + 4 * k));
                fprintf(stderr, n > 8 ? " ...\n" : "\n");
            } else {
                fprintf(stderr, "[PB] %08X word %08X (%s)\n", va, w,
                        (w & 3u) == 1u || (w & 0xE0000003u) == 0x20000000u ? "jump"
                        : (w & 3u) == 2u ? "call" : (w & 0xFFFFu) == 0x20000u ? "return" : "?");
            }
        }
        if (++words > (1u << 22)) {
            fprintf(stderr, "[D3D] push walk from %08X: no way back to %08X after "
                            "%u words, %u jumps; abandoned\n", start, end, words, jumps);
            return;
        }
        if ((w & 3u) == 1u || (w & 0xE0000003u) == 0x20000000u) {  /* JUMP */
            uint32_t target = (w & 3u) == 1u ? (w & 0xFFFFFFFCu) : (w & 0x1FFFFFFCu);
            if (va > piece)
                nv2a_pb_scan_segment(piece, va);
            va = piece = WINDOW(target);
            jumps++;
            continue;
        }
        if ((w & 0x00030003u) == 0u) {                               /* methods */
            uint32_t count = (w >> 18) & 0x7FFu;
            va += 4 + 4 * count;
            continue;
        }
        va += 4;                       /* CALL / RETURN: the executor's part */
    }
    if (va > piece)
        nv2a_pb_scan_segment(piece, va);
    TRACE("[D3D] push %08X..%08X: %u words, %u jumps\n", start, end, words, jumps);
}

/* ── The GPU thread ────────────────────────────────────────────────────── */

/* On the console the GPU reads the push buffer while the CPU goes on with
 * the next frame. Running each push at EndPush on the game's thread made the
 * game wait for every draw: in a match's 60 fps stretches that thread was
 * busy 100% of the time, three quarters of it in the executor (README "Match
 * frame-rate limit"). Now one host thread owns the executor and all of
 * Direct3D 11 (the window too: SDL's events are read on the thread that made
 * it), and the game queues work to it in order: pushes, clears, gamma, swaps,
 * and the rare set-up calls, which wait for their result.
 *
 * What keeps the game from overwriting what the GPU has not read yet is the
 * game's own fence, as on the console: 0x334E0 queues a software method whose
 * callback (0x33410) clears a flag and the main loop (0x33660) sleeps on it.
 * The callback now runs on this thread, so the thread has a guest stack and
 * TIB of its own. Our own ring is reused only once everything queued has run.
 *
 * NFL_GPU_SYNC=1: wait for every queued command (the old order of events, on
 * the GPU thread). NFL_GPU_FRAMES=<n> (default 1): swaps the game may be
 * ahead of the GPU thread. */
enum { CMD_SPAN = 1, CMD_CLEAR, CMD_PRESENT, CMD_GAMMA, CMD_CALL };
typedef struct {
    int kind;
    uint32_t a, b, c, d;
    void (*fn)(void);
    uint8_t ramp[3 * 256];
} GpuCmd;

#define GPU_QUEUE 256u
static GpuCmd s_q[GPU_QUEUE];
static uint64_t s_q_put, s_q_take, s_q_done;
static SRWLOCK s_q_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE s_q_work = CONDITION_VARIABLE_INIT;
static CONDITION_VARIABLE s_q_fin = CONDITION_VARIABLE_INIT;
static int s_gpu_sync = -1, s_gpu_frames = -1;

/* NFL_FRAME_LOG=1: one line per frame from each thread. [GAMEF] at Swap: the
 * game's frame time, how long it waited for the GPU thread (Swap's frame
 * limit, a full queue, BeginPush's drain) and its vblanks-a-frame value.
 * [GPUF] at the present: time in pushes, clears, the present itself (vsync
 * included) and idle, since the last present. Times in ms. */
static int s_frame_log = -1;
static double s_now_ms(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}
static int frame_log(void)
{
    if (s_frame_log < 0) {
        const char *e = getenv("NFL_FRAME_LOG");
        s_frame_log = e && *e && *e != '0';
    }
    return s_frame_log;
}
/* The lighting cube maps (the toolkit's --exclude-manual looks for these two
 * lines here, not in the include). */
extern void sub_000FDBC0_gen(void);
void sub_000FDBC0(void);
extern void sub_0020A240_gen(void);         /* play_test.inc */
void sub_0020A240(void);
extern void sub_000710E0_gen(void);         /* sync_test.inc */
void sub_000710E0(void);
extern void sub_00070920_gen(void);
void sub_00070920(void);
extern void sub_00070950_gen(void);
void sub_00070950(void);
extern void sub_00070970_gen(void);
void sub_00070970(void);
extern void sub_00048B50_gen(void);
void sub_00048B50(void);
extern void sub_00048BE0_gen(void);
void sub_00048BE0(void);
extern void sub_003D1350_gen(void);         /* netplay.inc */
void sub_003D1350(void);
extern void sub_003D13B0_gen(void);
void sub_003D13B0(void);
extern void sub_003D1410_gen(void);
void sub_003D1410(void);
extern void sub_003D1490_gen(void);
void sub_003D1490(void);
extern void sub_003D1520_gen(void);
void sub_003D1520(void);
extern void sub_0012C7F0_gen(void);
void sub_0012C7F0(void);
extern void sub_00128260_gen(void);
void sub_00128260(void);
extern void sub_0029FDD0_gen(void);
void sub_0029FDD0(void);
extern void sub_000DCA40_gen(void);
void sub_000DCA40(void);
extern void sub_000DBA30_gen(void);
void sub_000DBA30(void);
extern void sub_0029A3D0_gen(void);
extern void sub_0029A570_gen(void);
void sub_0029A570(void);
void sub_0029A3D0(void);
extern void sub_00045F20_gen(void);
void sub_00045F20(void);
extern void sub_0012A2F0_gen(void);
void sub_0012A2F0(void);
extern void sub_0012DDC0_gen(void);
void sub_0012DDC0(void);
extern void sub_00127FE0_gen(void);         /* live.inc */
extern void sub_002C29C0_gen(void);         /* live.inc */
void sub_00127FE0(void);
extern void sub_00129780_gen(void);
void sub_00129780(void);
extern void sub_0012B550_gen(void);
void sub_0012B550(void);
extern void sub_00299230_gen(void);
void sub_00299230(void);
extern void sub_0029A2E0_gen(void);
void sub_0029A2E0(void);
extern void sub_0029B6D0_gen(void);
void sub_0029B6D0(void);
extern void sub_0029E550_gen(void);
void sub_0029E550(void);
extern void sub_002A7420_gen(void);
void sub_002A7420(void);
extern void sub_0037BC51_gen(void);
void sub_0037BC51(void);
extern void sub_0037BC56_gen(void);
void sub_0037BC56(void);
extern void sub_0037BC5B_gen(void);
void sub_0037BC5B(void);
extern void sub_0037BC60_gen(void);
void sub_0037BC60(void);
extern void sub_0037BC65_gen(void);
void sub_0037BC65(void);
extern void sub_0037BC6A_gen(void);
void sub_0037BC6A(void);
extern void sub_0037BC86_gen(void);
void sub_0037BC86(void);
extern void sub_0037BCA7_gen(void);
void sub_0037BCA7(void);
extern void sub_0037BCCB_gen(void);
void sub_0037BCCB(void);
extern void sub_0037BD2B_gen(void);
void sub_0037BD2B(void);
extern void sub_0037BD5E_gen(void);
void sub_0037BD5E(void);
extern void sub_0037BD67_gen(void);
void sub_0037BD67(void);
extern void sub_0037BD70_gen(void);
void sub_0037BD70(void);
extern void sub_0037BE04_gen(void);
void sub_0037BE04(void);
extern void sub_00484DF9_gen(void);
void sub_00484DF9(void);
extern void sub_00484E04_gen(void);
void sub_00484E04(void);
extern void sub_00484E0F_gen(void);
void sub_00484E0F(void);
extern void sub_00484E26_gen(void);
void sub_00484E26(void);
extern void sub_00484E75_gen(void);
void sub_00484E75(void);
extern void sub_00484E84_gen(void);
void sub_00484E84(void);
extern void sub_00484EA0_gen(void);
void sub_00484EA0(void);
extern void sub_00499D20_gen(void);
void sub_00499D20(void);
extern void sub_00499D2B_gen(void);
void sub_00499D2B(void);
extern void sub_00499D36_gen(void);
void sub_00499D36(void);
extern void xdk_XOnlineLogon_gen(void);
extern void xdk_XLaunchNewImageA_gen(void);
extern void sub_002C3330_gen(void);
extern void sub_002A3C10(void);
extern void nfl_to_launcher(int online);        /* main.c */
void xdk_XOnlineLogon(void);
extern void sub_00499D50_gen(void);
void sub_00499D50(void);
extern void sub_00499D5B_gen(void);
void sub_00499D5B(void);
extern void sub_00499D71_gen(void);
void sub_00499D71(void);
extern void sub_00499D7C_gen(void);
void sub_00499D7C(void);
extern void sub_00499E0B_gen(void);
void sub_00499E0B(void);
extern void sub_00499E38_gen(void);
void sub_00499E38(void);
extern void sub_00499E85_gen(void);
void sub_00499E85(void);
extern void sub_00499E94_gen(void);
void sub_00499E94(void);
extern void sub_00499E9F_gen(void);
void sub_00499E9F(void);
extern void sub_00499EAA_gen(void);
void sub_00499EAA(void);
extern void sub_00499EFB_gen(void);
void sub_00499EFB(void);
extern void xdk_XOnlineMatchSessionCreate_gen(void);
void xdk_XOnlineMatchSessionCreate(void);
extern void xdk_XOnlineMatchSessionUpdate_gen(void);
void xdk_XOnlineMatchSessionUpdate(void);
extern void sub_00499F5B_gen(void);
void sub_00499F5B(void);
extern void sub_00499F66_gen(void);
void sub_00499F66(void);
extern void xdk_XOnlineMatchSearch_gen(void);
void xdk_XOnlineMatchSearch(void);
extern void xdk_XOnlineMatchSearchGetResults_gen(void);
void xdk_XOnlineMatchSearchGetResults(void);
extern void sub_00499FD7_gen(void);
void sub_00499FD7(void);
extern void xdk_XOnlineMatchSearchResultsLen_gen(void);
void xdk_XOnlineMatchSearchResultsLen(void);
extern void sub_0049A019_gen(void);
void sub_0049A019(void);
extern void sub_0049A02F_gen(void);
void sub_0049A02F(void);
extern void sub_0049A053_gen(void);
void sub_0049A053(void);
extern void sub_0049A05E_gen(void);
void sub_0049A05E(void);
extern void sub_0049A069_gen(void);
void sub_0049A069(void);
extern void sub_0049A074_gen(void);
void sub_0049A074(void);
extern void sub_0049A0A1_gen(void);
void sub_0049A0A1(void);
extern void sub_0049A0AC_gen(void);
void sub_0049A0AC(void);
extern void sub_0049A0B7_gen(void);
void sub_0049A0B7(void);
extern void sub_0049A0C2_gen(void);
void sub_0049A0C2(void);
extern void sub_0049A10F_gen(void);
void sub_0049A10F(void);
extern void sub_0049A11A_gen(void);
void sub_0049A11A(void);
extern void sub_0049A125_gen(void);
void sub_0049A125(void);
extern void sub_0049A152_gen(void);
void sub_0049A152(void);
extern void sub_0049A173_gen(void);
void sub_0049A173(void);
extern void sub_0049A194_gen(void);
void sub_0049A194(void);
extern void sub_0049A19F_gen(void);
void sub_0049A19F(void);
extern void sub_0049A1AA_gen(void);
void sub_0049A1AA(void);
extern void sub_0049A1B5_gen(void);
void sub_0049A1B5(void);
extern void sub_0049A1C0_gen(void);
void sub_0049A1C0(void);
extern void sub_0049A1CF_gen(void);
void sub_0049A1CF(void);
extern void sub_0049A1DA_gen(void);
void sub_0049A1DA(void);
extern void sub_0049A1FC_gen(void);
void sub_0049A1FC(void);
extern void sub_0049A21E_gen(void);
void sub_0049A21E(void);
extern void sub_0049A32E_gen(void);
void sub_0049A32E(void);
extern void sub_0049A339_gen(void);
void sub_0049A339(void);
extern void sub_0049A348_gen(void);
void sub_0049A348(void);
extern void sub_0049A357_gen(void);
void sub_0049A357(void);
extern void sub_0049B5C6_gen(void);
void sub_0049B5C6(void);
extern void sub_0049C4A5_gen(void);
void sub_0049C4A5(void);
extern void sub_0049C4B0_gen(void);
void sub_0049C4B0(void);
extern void sub_0049CB3C_gen(void);
void sub_0049CB3C(void);
extern void sub_0049CB47_gen(void);
void sub_0049CB47(void);
extern void sub_0049E055_gen(void);
void sub_0049E055(void);
extern void sub_0049E060_gen(void);
void sub_0049E060(void);
extern void sub_004A00B5_gen(void);
void sub_004A00B5(void);
extern void sub_004A00C4_gen(void);
void sub_004A00C4(void);
extern void sub_004A00D3_gen(void);
void sub_004A00D3(void);
extern void sub_004A00F8_gen(void);
void sub_004A00F8(void);
extern void sub_004A0122_gen(void);
void sub_004A0122(void);
extern void sub_004A012D_gen(void);
void sub_004A012D(void);
extern void sub_004A0147_gen(void);
void sub_004A0147(void);
extern void sub_004A077C_gen(void);
void sub_004A077C(void);
extern void sub_004A0787_gen(void);
void sub_004A0787(void);
extern void sub_004A18D6_gen(void);
void sub_004A18D6(void);
extern void sub_004A18E1_gen(void);
void sub_004A18E1(void);
extern void sub_004A18FB_gen(void);
void sub_004A18FB(void);
extern void sub_004A1906_gen(void);
void sub_004A1906(void);
extern void sub_004A1B5B_gen(void);
void sub_004A1B5B(void);
extern void sub_004A284E_gen(void);
void sub_004A284E(void);
extern void sub_004A2F2D_gen(void);
void sub_004A2F2D(void);
extern void sub_004A2F3C_gen(void);
void sub_004A2F3C(void);
extern void sub_004A2F6C_gen(void);
void sub_004A2F6C(void);
extern void sub_004A405B_gen(void);
void sub_004A405B(void);
extern void sub_004A406A_gen(void);
void sub_004A406A(void);
extern void sub_004A4643_gen(void);
void sub_004A4643(void);
extern void sub_004A4946_gen(void);
void sub_004A4946(void);
extern void sub_004A68AF_gen(void);
void sub_004A68AF(void);
#include "light_cube.inc"
#include "play_book.inc"
#include "create_plays.inc"
#include "play_test.inc"
#include "sync_test.inc"
#include "netplay.inc"
#include "live.inc"

static double s_game_wait_ms;              /* game thread, this frame */
static double s_gpu_span_ms, s_gpu_clear_ms, s_gpu_idle_ms, s_gpu_other_ms;
static unsigned s_gpu_spans;

static void gpu_wait(uint64_t seq)
{
    double t0 = frame_log() ? s_now_ms() : 0;
    AcquireSRWLockExclusive(&s_q_lock);
    while (s_q_done < seq)
        SleepConditionVariableSRW(&s_q_fin, &s_q_lock, INFINITE, 0);
    ReleaseSRWLockExclusive(&s_q_lock);
    if (t0) s_game_wait_ms += s_now_ms() - t0;
}

static void gpu_drain(void)
{
    uint64_t seq;
    AcquireSRWLockShared(&s_q_lock);
    seq = s_q_put;
    ReleaseSRWLockShared(&s_q_lock);
    gpu_wait(seq);
}

static void gpu_start(void);

/* Queue one command; returns its sequence number (done once s_q_done >= it). */
static uint64_t gpu_put(const GpuCmd *cmd)
{
    uint64_t seq;
    gpu_start();
    double t0 = frame_log() ? s_now_ms() : 0;
    AcquireSRWLockExclusive(&s_q_lock);
    while (s_q_put - s_q_done >= GPU_QUEUE)
        SleepConditionVariableSRW(&s_q_fin, &s_q_lock, INFINITE, 0);
    if (t0) s_game_wait_ms += s_now_ms() - t0;
    s_q[s_q_put % GPU_QUEUE] = *cmd;
    seq = ++s_q_put;
    WakeConditionVariable(&s_q_work);
    ReleaseSRWLockExclusive(&s_q_lock);
    if (s_gpu_sync)
        gpu_wait(seq);
    return seq;
}

/* Run fn on the GPU thread and wait for it. */
static void gpu_call(void (*fn)(void))
{
    GpuCmd cmd;
    cmd.kind = CMD_CALL;
    cmd.fn = fn;
    gpu_wait(gpu_put(&cmd));
}

static void gpu_run(GpuCmd *cmd)
{
    double t0 = frame_log() ? s_now_ms() : 0;
    switch (cmd->kind) {
    case CMD_SPAN:
        /* The hash memo may last the span: what a span reads the game leaves
         * alone until its fence has passed. */
        nv2a_pb_exec_span(1);
        run_span(cmd->a, cmd->b);
        nv2a_pb_exec_span(0);
        break;
    case CMD_CLEAR: {
        float zf;
        memcpy(&zf, &cmd->c, 4);
        gfx_clear(cmd->a, cmd->b, zf, cmd->d);
        break;
    }
    case CMD_PRESENT:
        /* NFL_SLOW_SHOT=<ms>:<file prefix>: the first 4 frames whose GPU span
         * passed <ms>, saved as <prefix><n>.bmp (what makes a frame slow). */
        if (t0) {
            static int on = -1, shots;
            static double ms;
            static char pre[400];
            if (on < 0) {
                const char *e = getenv("NFL_SLOW_SHOT");
                on = e && sscanf(e, "%lf:%399[^\n]", &ms, pre) == 2;
            }
            if (on && shots < 4 && s_gpu_span_ms > ms) {
                char path[512];
                snprintf(path, sizeof path, "%s%d.bmp", pre, shots++);
                gfx_shot_next_frame(path);
                fprintf(stderr, "[SLOWSHOT] %s: span %.2f ms\n", path, s_gpu_span_ms);
            }
        }
        gfx_present();
        rotate_buffers();
        if (t0) {
            static unsigned n;
            static uint32_t last[3];
            uint32_t now[3];
            double ph[8];
            nv2a_pb_exec_counters(now);
            nv2a_pb_exec_phase_ms(ph);
            fprintf(stderr, "[GPUF] %u span %.2f (%u) clear %.2f present %.2f other %.2f idle %.2f"
                            " batches %u verts %u tris %u | xf %.2f asm %.2f be %.2f"
                            " (first %.2f small %.2f dedup %.2f nsmall %.0f nbig %.0f)\n",
                    ++n, s_gpu_span_ms, s_gpu_spans, s_gpu_clear_ms, s_now_ms() - t0,
                    s_gpu_other_ms, s_gpu_idle_ms, now[0] - last[0], now[1] - last[1],
                    now[2] - last[2], ph[0], ph[1], ph[2], ph[3], ph[4], ph[5], ph[6], ph[7]);
            memcpy(last, now, sizeof last);
            s_gpu_span_ms = s_gpu_clear_ms = s_gpu_idle_ms = s_gpu_other_ms = 0;
            s_gpu_spans = 0;
            return;
        }
        break;
    case CMD_GAMMA:
        gfx_set_gamma(cmd->ramp);
        break;
    case CMD_CALL:
        cmd->fn();
        break;
    }
    /* Small batches the executor left with its workers (nv2a_pb_exec.c's
     * pipeline) are drawn before the command counts as done. */
    nv2a_pb_exec_drain();
    if (t0) {
        double d = s_now_ms() - t0;
        if (cmd->kind == CMD_SPAN) { s_gpu_span_ms += d; s_gpu_spans++; }
        else if (cmd->kind == CMD_CLEAR) s_gpu_clear_ms += d;
        else s_gpu_other_ms += d;
    }
}

extern volatile DWORD g_prof_gpu_tid;

static DWORD WINAPI gpu_thread(LPVOID unused)
{
    g_prof_gpu_tid = GetCurrentThreadId();
    static GpuCmd cmd;
    int slot;
    (void)unused;
    g_fs_base = xbox_AllocThreadTib();
    slot = xbox_worker_stack_alloc();
    if (slot < 0 || !g_fs_base)
        fprintf(stderr, "[D3D] GPU thread: no guest stack / TIB (GPU callbacks will fail)\n");
    else
        g_esp = XBOX_WORKER_STACK_TOP(slot);
    for (;;) {
        double ti = frame_log() ? s_now_ms() : 0;
        AcquireSRWLockExclusive(&s_q_lock);
        while (s_q_take == s_q_put)
            SleepConditionVariableSRW(&s_q_work, &s_q_lock, INFINITE, 0);
        if (ti) s_gpu_idle_ms += s_now_ms() - ti;
        cmd = s_q[s_q_take % GPU_QUEUE];
        s_q_take++;
        ReleaseSRWLockExclusive(&s_q_lock);
        gpu_run(&cmd);
        AcquireSRWLockExclusive(&s_q_lock);
        s_q_done++;
        WakeAllConditionVariable(&s_q_fin);
        ReleaseSRWLockExclusive(&s_q_lock);
    }
}

static void gpu_start(void)
{
    static int started;
    HANDLE h;
    if (started)
        return;
    started = 1;
    {
        const char *e = getenv("NFL_GPU_SYNC");
        s_gpu_sync = e && *e && *e != '0';
        e = getenv("NFL_GPU_FRAMES");
        s_gpu_frames = e ? atoi(e) : 1;
        if (s_gpu_frames < 0) s_gpu_frames = 0;
        if (s_gpu_frames > 8) s_gpu_frames = 8;
    }
    h = CreateThread(NULL, 0, gpu_thread, NULL, 0, NULL);
    if (!h) {
        fprintf(stderr, "[D3D] GPU thread: CreateThread failed (%lu)\n",
                (unsigned long)GetLastError());
        ExitProcess(1);
    }
    CloseHandle(h);
    fprintf(stderr, "[D3D] GPU thread started (%s, %d frame%s ahead)\n",
            s_gpu_sync ? "synchronous" : "asynchronous", s_gpu_frames,
            s_gpu_frames == 1 ? "" : "s");
}

/* CreateDevice's renderer part, on the GPU thread. */
static void device_setup_on_gpu(void)
{
    gfx_init(s_width, s_height);
    nv2a_pb_set_swmethod_hook(swmethod_hook);
    gfx_resize(s_width, s_height);
    s_color_now = 0;
    gfx_set_display_buffers(s_buffers, s_nbuffers);
    gfx_set_display_surface(s_buffers[0]);
    send_surface_setup();
}

/* ── The replacements ──────────────────────────────────────────────────── */

/* Direct3D_SetPushBufferSize(BasePushBufferSize, KickOffSize) */
void sub_00420120(void)
{
    TRACE("[D3D] SetPushBufferSize(%u, %u)\n", ARG(0), ARG(1));
    RET(2);
}

/* Direct3D_CreateDevice(Adapter, DeviceType, hFocusWindow, BehaviorFlags,
 *                       pPresentationParameters, ppReturnedDeviceInterface) */
void sub_00420160(void)
{
    uint32_t pp = ARG(4), out = ARG(5);

    if (pp) {
        s_width  = MEM32(pp + 0x00) ? MEM32(pp + 0x00) : 640;
        s_height = MEM32(pp + 0x04) ? MEM32(pp + 0x04) : 480;
        fprintf(stderr, "[D3D] CreateDevice %ux%u fmt %X count %u ms %X swap %u "
                        "autodepth %u/%X flags %X refresh %u interval %X\n",
                s_width, s_height, MEM32(pp + 0x08), MEM32(pp + 0x0C),
                MEM32(pp + 0x10), MEM32(pp + 0x14), MEM32(pp + 0x20),
                MEM32(pp + 0x24), MEM32(pp + 0x28), MEM32(pp + 0x2C),
                MEM32(pp + 0x30));
        TRACE("[D3D]   BufferSurfaces %08X %08X %08X depth %08X\n",
                MEM32(pp + 0x34), MEM32(pp + 0x38), MEM32(pp + 0x3C), MEM32(pp + 0x40));
        for (int k = 0; k < 4; k++) {
            uint32_t sp = MEM32(pp + 0x34 + 4 * k);
            if (sp) TRACE("[D3D]   surface %d: %08X %08X %08X %08X %08X %08X\n", k,
                            MEM32(sp), MEM32(sp + 4), MEM32(sp + 8), MEM32(sp + 12), MEM32(sp + 16), MEM32(sp + 20));
        }
    }
    if (!s_device || s_width != s_surf_w || s_height != s_surf_h) {
        gpu_drain();                    /* nothing queued may still use the old surfaces */
        /* The game creates the device twice: 640x480 at boot, then at the
         * mode it chose (720x480). Surfaces follow the size; the ring and the
         * device block are made once. */
        if (!s_device) {
            s_ring = xbox_ContiguousAlloc(RING_BLOCK, 0x1000);
            if (s_ring)
                create_plays_init(s_ring + RING_BYTES);
            s_device = xbox_ContiguousAlloc(DEVICE_BYTES, 0x1000);
            s_ring_put = s_ring;
        }
        /* D3DPRESENT_PARAMETERS.BufferSurfaces[] / DepthStencilSurface: a
         * title may hand D3D its own frame buffers, and then D3D allocates
         * none. The game's second device does, from the top of its memory
         * arena; allocating more here took 2.7 MB the console never spends
         * (and, with the arena sized as on the console, did not fit). The
         * surface's Data is its physical address, Size packs width - 1,
         * height - 1 and pitch / 64 - 1. Swap rotates them
         * (rotate_buffers); NFL_ONE_BUFFER=1 keeps to the first. */
        if (s_own_surfaces) {
            xbox_ContiguousFree(s_color_va);
            xbox_ContiguousFree(s_zeta_va);
            s_own_surfaces = 0;
        }
        if (pp && MEM32(pp + 0x34) && MEM32(pp + 0x40)) {
            uint32_t cs = MEM32(pp + 0x34), zs = MEM32(pp + 0x40);
            s_color_va = 0x80000000u | MEM32(cs + 4);
            s_zeta_va = 0x80000000u | MEM32(zs + 4);
            s_pitch = ((MEM32(cs + 0x10) >> 24) + 1) * 64;
            s_zpitch = ((MEM32(zs + 0x10) >> 24) + 1) * 64;
            s_buffers[0] = s_color_va;
            s_nbuffers = 1;
            /* BackBufferCount + 1 of them (a count of 0 means 1) */
            for (uint32_t k = 1; k <= (MEM32(pp + 0x0C) ? MEM32(pp + 0x0C) : 1) && k < 3; k++) {
                uint32_t bs = MEM32(pp + 0x34 + 4 * k);
                if (!bs || getenv("NFL_ONE_BUFFER"))
                    break;
                s_buffers[s_nbuffers++] = 0x80000000u | MEM32(bs + 4);
            }
        } else {
            s_color_va = xbox_ContiguousAlloc(s_width * s_height * 4, 0x1000);
            s_zeta_va = xbox_ContiguousAlloc(s_width * s_height * 4, 0x1000);
            s_pitch = s_zpitch = 0;
            s_buffers[0] = s_color_va;
            s_nbuffers = 1;
            s_own_surfaces = 1;
        }
        s_surf_w = s_width;
        s_surf_h = s_height;
        if (!s_ring || !s_device || !s_color_va || !s_zeta_va) {
            fprintf(stderr, "[D3D] CreateDevice: contiguous memory exhausted\n");
            g_eax = 0x8007000Eu;                       /* E_OUTOFMEMORY */
            RET(6);
            return;
        }
        memset((void *)XBOX_PTR(s_device), 0, DEVICE_BYTES);
        for (int i = 0; i < 256; i++)
            s_gamma[i] = s_gamma[256 + i] = s_gamma[512 + i] = (uint8_t)i;
        gpu_call(device_setup_on_gpu);
        start_vblank_thread();
    }
    if (out)
        MEM32(out) = s_device;
    g_eax = 0;                                          /* D3D_OK */
    RET(6);
}

/* D3DDevice_SetGammaRamp(dwFlags, pRamp) */
void sub_00420280(void)
{
    uint32_t ramp = ARG(1);
    s_gamma_flags = ARG(0);
    if (ramp) {
        for (int i = 0; i < 3 * 256; i++)
            s_gamma[i] = MEM8(ramp + i);
        if (getenv("NFL_TRACE_GAMMA")) {
            fprintf(stderr, "[GAMMA] SetGammaRamp flags %u:", s_gamma_flags);
            for (int c = 0; c < 3; c++) {
                fprintf(stderr, " %c", "RGB"[c]);
                for (int i = 0; i < 256; i += 32)
                    fprintf(stderr, " %u", s_gamma[c * 256 + i]);
                fprintf(stderr, " %u", s_gamma[c * 256 + 255]);
            }
            fprintf(stderr, "\n");
        }
        {
            static GpuCmd cmd;
            cmd.kind = CMD_GAMMA;
            memcpy(cmd.ramp, s_gamma, sizeof cmd.ramp);
            gpu_put(&cmd);
        }
    }
    RET(2);
}

/* D3DDevice_GetGammaRamp(pRamp) */
void sub_00420310(void)
{
    uint32_t ramp = ARG(0);
    if (ramp)
        for (int i = 0; i < 3 * 256; i++)
            MEM8(ramp + i) = s_gamma[i];
    RET(1);
}

/* D3DDevice_Release() */
void sub_00420730(void)
{
    /* The game releases its boot device just before it sizes its memory
     * arena (the largest contiguous block it can get, 0x206C3), then makes
     * the real one. D3D's final Release frees the device's push buffer and
     * surfaces, so on hardware that memory is part of the arena; keeping it
     * here made the arena 3.4 MB smaller. */
    TRACE("[D3D] Release (caller %08X)\n", MEM32(g_esp));
    if (s_device) {
        gpu_drain();
        if (s_own_surfaces) {
            xbox_ContiguousFree(s_color_va);
            xbox_ContiguousFree(s_zeta_va);
            s_own_surfaces = 0;
        }
        xbox_ContiguousFree(s_device);
        xbox_ContiguousFree(s_ring);
        s_color_va = s_zeta_va = s_device = s_ring = 0;
        s_surf_w = s_surf_h = 0;
    }
    g_eax = 0;
    RET(0);
}

/* D3DDevice_KickPushBuffer(): pushes already ran at EndPush. */
void sub_00420790(void)
{
    RET(0);
}

/* The vertical blank, 60 times a second. On hardware D3D's GPU interrupt
 * handler calls the callback; here a host thread does, on a guest worker
 * stack and a TIB of its own (as the toolkit's APU and USB models deliver
 * their interrupts). NFL 2K5's callback (0x26EE0) only counts: a frame
 * counter at 0xA6A9B4 and a countdown at 0xA6A9B0 that its loop paces on. */
static void run_vblank_callback(uint32_t swaps);

/* NFL_PEEK="va[:n][,va[:n]...]": print n dwords (default 8) at each guest
 * address, 5 s after the vblank callback starts. "*va" reads the pointer at
 * va first (one level). A bring-up aid. */
extern volatile uint32_t *g_bridge_thread_esp[];
extern uint32_t g_bridge_thread_ctx[];
extern volatile LONG g_bridge_thread_count;

/* Guest stacks of the spawned threads: the dwords that look like return
 * addresses into the title's code. */
static void dump_thread_stacks(void)
{
    LONG n = g_bridge_thread_count, k;
    for (k = 0; k < n && k < 32; k++) {
        uint32_t esp = g_bridge_thread_esp[k] ? *g_bridge_thread_esp[k] : 0, i;
        fprintf(stderr, "[STACK] thread ctx %08X esp %08X:", g_bridge_thread_ctx[k], esp);
        for (i = 0; esp && i < 256; i++) {
            uint32_t v = MEM32(esp + 4 * i);
            if (v >= 0x11000 && v < 0x4E0000)
                fprintf(stderr, " %08X", v);
        }
        fprintf(stderr, "\n");
    }
}

static void peek_memory(void)
{
    const char *spec = getenv("NFL_PEEK");
    if (getenv("NFL_STACKS"))
        dump_thread_stacks();
    char buf[512], *tok, *ctx = NULL;
    if (!spec)
        return;
    strncpy(buf, spec, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        int deref = *tok == '*';
        char *end;
        uint32_t va = (uint32_t)strtoul(tok + deref, &end, 16), n = 8;
        if (*end == ':')
            n = (uint32_t)strtoul(end + 1, NULL, 0);
        if (deref)
            va = MEM32(va);
        fprintf(stderr, "[PEEK] %s -> %08X:", tok, va);
        for (uint32_t i = 0; i < n && va; i++)
            fprintf(stderr, "%s %08X", (i % 8) ? "" : "\n   ", MEM32(va + 4 * i));
        fprintf(stderr, "\n");
    }
}
static volatile LONG s_swaps;
static volatile LONG s_vblank_alive;

static DWORD WINAPI vblank_thread(LPVOID unused)
{
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL,
                        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER freq, start, now;
    uint64_t ticks = 0;
    int slot;
    (void)unused;

    InterlockedExchange(&s_vblank_alive, 1);
    TRACE("[D3D] vblank thread starting\n");
    g_fs_base = xbox_AllocThreadTib();
    slot = xbox_worker_stack_alloc();
    TRACE("[D3D] vblank thread: TIB %08X, stack slot %d\n", g_fs_base, slot);
    if (slot < 0 || !g_fs_base) {
        fprintf(stderr, "[D3D] vblank thread: no guest stack / TIB\n");
        return 0;
    }
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    for (;;) {
        int64_t due_ns;
        ticks++;
        QueryPerformanceCounter(&now);
        {
            /* Whole seconds apart: together with the 1000000000 they passed 64 bits after 922 s, and the game, which
             * waits for these ticks, stood still from then on. */
            const int64_t t = now.QuadPart - start.QuadPart;
            due_ns = (int64_t)(ticks / 60) * 1000000000ll + (int64_t)(ticks % 60) * 1000000000ll / 60
                   - t / freq.QuadPart * 1000000000ll - t % freq.QuadPart * 1000000000ll / freq.QuadPart;
        }
        if (due_ns > 0) {
            if (timer) {
                LARGE_INTEGER due;
                due.QuadPart = -(due_ns / 100);
                SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
                WaitForSingleObject(timer, INFINITE);
            } else {
                Sleep((DWORD)(due_ns / 1000000));
            }
        }
        if (!s_vblank_cb)
            continue;
        g_esp = XBOX_WORKER_STACK_TOP(slot);
        g_eax = g_ecx = g_edx = g_ebx = g_esi = g_edi = 0;
        run_vblank_callback((uint32_t)s_swaps);
        xbox_WakeDelayedThreads();          /* the title polls its countdown */
        if (ticks == 300)
            peek_memory();
        if (ticks <= 3 || ticks % 300 == 0)
            TRACE("[D3D] vblank %llu: counter %u countdown %d, game's vblanks a frame %u\n",
                  (unsigned long long)ticks, MEM32(0xA6A9B4), (int)MEM32(0xA6A9B0),
                  MEM32(0xA6A9AC));
        {
            /* PRAMDAC 0x84C: only sub_00033DF0 writes it (a colour, then 0). */
            static uint32_t last84c;
            uint32_t v = MEM32(0xFD68084Cu);
            if (v != last84c)
                TRACE("[D3D] vblank %llu: PRAMDAC 0x84C = %06X\n", (unsigned long long)ticks, v);
            last84c = v;
        }
    }
}

/* Started with the device rather than when the game sets its callback: a
 * native thread created later, once the game's threads are running, was
 * seen never to start. */
static void start_vblank_thread(void)
{
    static int started;
    HANDLE h;
    if (started)
        return;
    started = 1;
    play_book_init();
    h = CreateThread(NULL, 0, vblank_thread, NULL, 0, NULL);
    if (!h) {
        fprintf(stderr, "[D3D] vblank thread: CreateThread failed (%lu)\n",
                (unsigned long)GetLastError());
        return;
    }
    SetThreadPriority(h, THREAD_PRIORITY_HIGHEST);
    CloseHandle(h);
}

/* D3DDevice_SetVerticalBlankCallback(pCallback) */
void sub_00420810(void)
{
    static int started;
    (void)started;
    s_vblank_cb = ARG(0);
    TRACE("[D3D] SetVerticalBlankCallback(%08X), vblank thread alive %ld\n",
          s_vblank_cb, (long)s_vblank_alive);
    RET(1);
}

/* D3DDevice_SetFlickerFilter(Filter) / SetSoftDisplayFilter(Enable): TV only. */
void sub_004209F0(void) { RET(1); }
void sub_00420A40(void) { RET(1); }

/* D3DDevice_GetDisplayFieldStatus(pFieldStatus): {Field, VBlankCount} */
void sub_00422C20(void)
{
    uint32_t p = ARG(0);
    if (p) {
        MEM32(p + 0) = 3;                   /* D3DFIELD_PROGRESSIVE */
        MEM32(p + 4) = vblank_count();
    }
    RET(1);
}

/* The vertical blank callback, as the XDK's vblank DPC calls it:
 * cdecl, one argument (D3DVBLANKDATA *: {VBlank, Swap, Flags}). */
static void run_vblank_callback(uint32_t swaps)
{
    static uint32_t data;
    recomp_func_t fn;
    if (!s_vblank_cb)
        return;
    fn = recomp_lookup(s_vblank_cb);
    if (!fn) {
        fprintf(stderr, "[D3D] vblank callback %08X is not code\n", s_vblank_cb);
        s_vblank_cb = 0;
        return;
    }
    if (!data)
        data = xbox_ContiguousAlloc(0x1000, 0x1000);
    MEM32(data + 0) = vblank_count();
    MEM32(data + 4) = swaps;
    MEM32(data + 8) = 0;
    PUSH32(g_esp, data);
    PUSH32(g_esp, 0);                       /* return address */
    fn();
    g_esp += 4;                             /* cdecl: the caller pops */
}

/* D3D's software methods (NV097_NO_OPERATION with a parameter), which the
 * console GPU traps to D3D's interrupt handler. The title's own push-buffer
 * code uses one: 0x334E0 writes {0x1D8C: function, 0x1D90: context},
 * WAIT_FOR_IDLE, then NO_OPERATION(7), and the main loop (0x33660) waits for
 * the function (0x33410) to clear context+8 -- D3D's InsertCallback. The
 * handler calls function(context), cdecl, in push-buffer order. Other
 * parameters are logged once each and left alone. */
static int swmethod_hook(uint32_t param, const uint32_t *regs)
{
    static uint32_t seen;
    if (param == 6 || param == 7) {     /* read / write callbacks */
        uint32_t fn_va = regs[0x1D8C / 4], ctx = regs[0x1D90 / 4];
        recomp_func_t fn = recomp_lookup(fn_va);
        uint32_t save[7];
        if (!fn) {
            fprintf(stderr, "[D3D] GPU callback %08X is not code\n", fn_va);
            return 1;
        }
        save[0] = g_eax; save[1] = g_ecx; save[2] = g_edx; save[3] = g_ebx;
        save[4] = g_esi; save[5] = g_edi; save[6] = g_ebp;
        {
            uint32_t esp = g_esp;
            PUSH32(g_esp, ctx);
            PUSH32(g_esp, 0);               /* return address */
            fn();
            g_esp = esp;                    /* cdecl: the caller pops */
        }
        g_eax = save[0]; g_ecx = save[1]; g_edx = save[2]; g_ebx = save[3];
        g_esi = save[4]; g_edi = save[5]; g_ebp = save[6];
        xbox_WakeDelayedThreads();          /* the title polls for this */
        return 1;
    }
    if (param < 32 && !(seen & (1u << param))) {
        seen |= 1u << param;
        fprintf(stderr, "[D3D] software method NO_OPERATION(%u) not handled "
                "(0x1D8C %08X, 0x1D90 %08X)\n", param,
                regs[0x1D8C / 4], regs[0x1D90 / 4]);
    }
    return 0;
}

extern volatile LONG g_prof_swaps;   /* prof.c, NFL_PROF_STALL */

/* D3DDevice_Swap(Flags) */
void sub_00424790(void)
{
    static uint32_t swaps;
    uint32_t flags = ARG(0);
    swaps++;
    TRACE("[D3D] Swap(%X) #%u\n", flags, swaps);
    InterlockedExchange(&s_swaps, (LONG)swaps);
    InterlockedExchange(&g_prof_swaps, (LONG)swaps);
    trace_man(swaps);
    trace_spots(swaps);
    pt_watch();
    trace_practice(swaps);
    {
        /* At most s_gpu_frames swaps queued and not yet shown, as D3D bounds
         * how far the CPU runs ahead of the GPU. */
        static uint64_t presents[9];
        GpuCmd cmd;
        cmd.kind = CMD_PRESENT;
        presents[swaps % 9] = gpu_put(&cmd);
        if (swaps > (uint32_t)s_gpu_frames)
            gpu_wait(presents[(swaps - (uint32_t)s_gpu_frames) % 9]);
    }
    if (frame_log()) {
        static double last;
        double now = s_now_ms();
        fprintf(stderr, "[GAMEF] %u dt %.2f wait %.2f vb %u\n", swaps,
                last ? now - last : 0, s_game_wait_ms, MEM32(0xA6A9AC));
        /* The game's own frame interval (vblanks a frame, 0xA6A9AC) when it
         * changes, with what set it: the push / pop pair 0x64620 / 0x64650
         * (depth 0xA83CE0, saved 0xA83CE4, minimum 0xA83CE8) or 0x745F0
         * (flag 0xA84B00, saved 0xA84B04). */
        {
            static uint32_t last_vb = 0xFFFFFFFFu;
            uint32_t vb = MEM32(0xA6A9AC);
            if (vb != last_vb)
                fprintf(stderr, "[VBI] swap %u interval %u -> %u | push depth %u saved %u min %u"
                        " | set flag %u saved %u\n", swaps, last_vb, vb, MEM32(0xA83CE0),
                        MEM32(0xA83CE4), MEM32(0xA83CE8), MEM32(0xA84B00), MEM32(0xA84B04));
            last_vb = vb;
        }
        last = now;
        s_game_wait_ms = 0;
    }
    g_eax = swaps;
    RET(1);
}

/* D3DDevice_Clear(Count, pRects, Flags, Color, Z, Stencil) */
void sub_00424AC0(void)
{
    uint32_t flags = ARG(2), color = ARG(3), z = ARG(4), stencil = ARG(5);
    GpuCmd cmd;
    if (ARG(0))
        TRACE("[D3D] Clear with %u rects (whole surface cleared)\n", ARG(0));
    cmd.kind = CMD_CLEAR;
    cmd.a = flags; cmd.b = color; cmd.c = z; cmd.d = stencil;
    gpu_put(&cmd);
    RET(6);
}

/* D3DDevice_DrawVerticesUP(PrimitiveType, VertexCount, pVertexStreamZeroData,
 * VertexStreamZeroStride): the game's one use (sub_00033CE0) draws four
 * zeroed vertices to flush state at init. Nothing to draw. */
void sub_004251A0(void)
{
    TRACE("[D3D] DrawVerticesUP(%u, %u) ignored\n", ARG(0), ARG(1));
    RET(4);
}

/* D3DDevice_BeginPush(Count): space for Count dwords. */
void sub_00426090(void)
{
    uint32_t count = ARG(0), bytes = count * 4 + 64;

    if (s_push_start)
        fprintf(stderr, "[D3D] BeginPush(%u) while a push is open (%08X)\n",
                count, s_push_start);
    if (bytes > RING_BYTES) {
        fprintf(stderr, "[D3D] BeginPush(%u): larger than the ring\n", count);
        bytes = RING_BYTES;
    }
    if (s_ring_put + bytes > s_ring + RING_BYTES) {
        gpu_drain();                         /* every earlier push has run */
        s_ring_put = s_ring;
    }
    s_push_start = s_ring_put;
    g_eax = s_ring_put;
    RET(1);
}

/* D3DDevice_EndPush(pPush): pPush is one past the last dword written. */
void sub_004260B0(void)
{
    uint32_t end = ARG(0);

    if (!s_push_start) {
        fprintf(stderr, "[D3D] EndPush(%08X) with no push open\n", end);
    } else if (end < s_push_start || end > s_ring + RING_BYTES) {
        fprintf(stderr, "[D3D] EndPush(%08X) outside the push at %08X\n",
                end, s_push_start);
    } else {
        /* Run on the GPU thread, in order with everything else queued. */
        GpuCmd cmd;
        cmd.kind = CMD_SPAN;
        cmd.a = s_push_start;
        cmd.b = end;
        gpu_put(&cmd);
        s_ring_put = (end + 63) & ~63u;
    }
    s_push_start = 0;
    RET(1);
}

/* 0x004266E0: `mov eax, 1; ret 4` (XbSymbolDatabase leaves it unnamed). The
 * game calls it once with 0 before the device exists and stores the result. */
void sub_004266E0(void)
{
    g_eax = 1;
    RET(1);
}

/* ---- XNet (not D3D, but replaced the same way) ----------------------------
 * XNetGetTitleXnAddr(pAddr) / XNetGetDebugXnAddr(pAddr): stdcall wrappers that
 * return XNET_GET_XNADDR_NONE (1) when the stack is not running, else ask the
 * stack. No network card is emulated, so the stack answered PENDING (0) until
 * its DHCP attempts timed out, and the boot code (sub_00045E60) polled both
 * every millisecond for about 20 s. Without a link the answer is NONE: the
 * game then runs as a console with no network cable. pAddr is left alone. */
void sub_00484EAB(void) { g_eax = 1; RET(1); }
void sub_00484EB6(void) { g_eax = 1; RET(1); }
