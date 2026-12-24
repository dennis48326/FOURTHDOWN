/**
 * NFL_PROF=<seconds>[:<period>]: a sampling profiler for the recompiled game.
 *
 * A thread suspends every other thread of the process each millisecond,
 * reads its instruction pointer and counts it. After <seconds> (and every
 * <period> seconds after that, if given) it prints the busiest functions per
 * thread, named from the PDB (recompiled functions carry their guest VA in
 * their names), and resets the counts. Debug aid only.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_THREADS 64
#define MAX_PCS     8192
#define DEPTH       24
#define MAX_STACKS  200000

/* NFL_PROF_STACKS=1: also unwind each sample and report inclusive counts
 * (every function on the stack), for threads in NFL_PROF_TID or the busiest. */
typedef struct { DWORD tid; DWORD64 pc[DEPTH]; int n; } Stack;
static Stack *s_stacks;
static int s_nstacks, s_want_stacks;
static int s_min_stacks = 200;
/* NFL_PROF_STACKS=gpu: stacks of the GPU thread only (it sets this id);
 * NFL_PROF_STACK_FROM=<s>: none before that many seconds. */
volatile DWORD g_prof_gpu_tid;
/* Swaps made, for NFL_PROF_STALL. */
volatile LONG g_prof_swaps;

typedef struct { DWORD64 pc; unsigned n; } PcCount;
typedef struct {
    DWORD tid;
    HANDLE h;
    unsigned total;
    PcCount pcs[MAX_PCS];
    int npcs;
} ThreadProf;

static ThreadProf s_threads[MAX_THREADS];
static int s_nthreads;

static ThreadProf *thread_slot(DWORD tid)
{
    for (int i = 0; i < s_nthreads; i++)
        if (s_threads[i].tid == tid)
            return &s_threads[i];
    if (s_nthreads == MAX_THREADS)
        return NULL;
    ThreadProf *t = &s_threads[s_nthreads];
    t->h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                      FALSE, tid);
    if (!t->h)
        return NULL;
    t->tid = tid;
    s_nthreads++;
    return t;
}

static void count_pc(ThreadProf *t, DWORD64 pc)
{
    /* Bucket by function: names are resolved at report time, so keep raw PCs
     * but merge exact repeats. */
    for (int i = 0; i < t->npcs; i++)
        if (t->pcs[i].pc == pc) { t->pcs[i].n++; t->total++; return; }
    if (t->npcs < MAX_PCS) {
        t->pcs[t->npcs].pc = pc;
        t->pcs[t->npcs].n = 1;
        t->npcs++;
    }
    t->total++;
}

typedef struct { char name[128]; unsigned n; } FnCount;

static int by_count(const void *a, const void *b)
{
    return (int)((const FnCount *)b)->n - (int)((const FnCount *)a)->n;
}

static void report(double secs)
{
    static FnCount fns[MAX_PCS];
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
    HANDLE proc = GetCurrentProcess();

    fprintf(stderr, "[PROF] ---- %.1f s ----\n", secs);
    for (int ti = 0; ti < s_nthreads; ti++) {
        ThreadProf *t = &s_threads[ti];
        int nf = 0;
        if (t->total < 20) { t->total = 0; t->npcs = 0; continue; }
        for (int i = 0; i < t->npcs; i++) {
            DWORD64 disp = 0;
            const char *name = "?";
            memset(buf, 0, sizeof buf);
            sym->SizeOfStruct = sizeof(SYMBOL_INFO);
            sym->MaxNameLen = 255;
            if (SymFromAddr(proc, t->pcs[i].pc, &disp, sym))
                name = sym->Name;
            int k;
            for (k = 0; k < nf && strcmp(fns[k].name, name); k++) {}
            if (k == nf) {
                strncpy(fns[nf].name, name, sizeof fns[nf].name - 1);
                fns[nf].name[sizeof fns[nf].name - 1] = 0;
                fns[nf].n = 0;
                nf++;
            }
            fns[k].n += t->pcs[i].n;
        }
        qsort(fns, nf, sizeof fns[0], by_count);
        fprintf(stderr, "[PROF] thread %lu: %u samples\n", t->tid, t->total);
        static int top = -1;
        if (top < 0) top = getenv("NFL_PROF_TOP") ? atoi(getenv("NFL_PROF_TOP")) : 12;
        for (int i = 0; i < nf && i < top; i++)
            fprintf(stderr, "[PROF]   %5.1f%% %s\n", 100.0 * fns[i].n / t->total, fns[i].name);
        t->total = 0;
        t->npcs = 0;
    }
    fflush(stderr);
}

static void unwind(CONTEXT *c, DWORD tid)
{
    Stack *st = &s_stacks[s_nstacks];
    st->tid = tid;
    st->n = 0;
    while (st->n < DEPTH && c->Rip) {
        DWORD64 base = 0;
        PVOID handler;
        DWORD64 frame;
        PRUNTIME_FUNCTION f;
        st->pc[st->n++] = c->Rip;
        f = RtlLookupFunctionEntry(c->Rip, &base, NULL);
        if (!f) {                       /* leaf: return address at [rsp] */
            c->Rip = *(DWORD64 *)c->Rsp;
            c->Rsp += 8;
        } else {
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c->Rip, f, c, &handler, &frame, NULL);
        }
    }
    s_nstacks++;
}

static void report_stacks(void)
{
    static FnCount fns[4096];
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
    HANDLE proc = GetCurrentProcess();
    const char *want = getenv("NFL_PROF_TID");

    for (int ti = 0; ti < s_nthreads; ti++) {
        DWORD tid = s_threads[ti].tid;
        int nf = 0, ns = 0;
        if (want && (DWORD)atoi(want) != tid) continue;
        for (int i = 0; i < s_nstacks; i++) {
            const char *seen[DEPTH];
            int nseen = 0;
            if (s_stacks[i].tid != tid) continue;
            ns++;
            for (int d = 0; d < s_stacks[i].n; d++) {
                DWORD64 disp = 0;
                const char *name = "?";
                int k, dup = 0;
                memset(buf, 0, sizeof buf);
                sym->SizeOfStruct = sizeof(SYMBOL_INFO);
                sym->MaxNameLen = 255;
                if (SymFromAddr(proc, s_stacks[i].pc[d], &disp, sym))
                    name = sym->Name;
                for (k = 0; k < nf && strcmp(fns[k].name, name); k++) {}
                if (k == nf) {
                    if (nf == 4096) continue;
                    strncpy(fns[nf].name, name, sizeof fns[nf].name - 1);
                    fns[nf].name[sizeof fns[nf].name - 1] = 0;
                    fns[nf].n = 0;
                    nf++;
                }
                for (int q = 0; q < nseen; q++) if (seen[q] == fns[k].name) dup = 1;
                if (!dup) { fns[k].n++; seen[nseen++] = fns[k].name; }
            }
        }
        if (ns < s_min_stacks) continue;
        qsort(fns, nf, sizeof fns[0], by_count);
        fprintf(stderr, "[PROF] thread %lu inclusive (%d stacks):\n", tid, ns);
        for (int i = 0; i < nf && i < 40; i++)
            fprintf(stderr, "[PROF]   %5.1f%% %s\n", 100.0 * fns[i].n / ns, fns[i].name);
        /* NFL_PROF_CALLERS=<fn>[,<fn>]: who called each, by the frame above it. */
        {
            const char *cw = getenv("NFL_PROF_CALLERS");
            char list[256];
            if (cw) {
                strncpy(list, cw, sizeof list - 1);
                list[sizeof list - 1] = 0;
                for (char *fn = strtok(list, ","); fn; fn = strtok(NULL, ",")) {
                    int nc = 0;
                    for (int i = 0; i < s_nstacks; i++) {
                        if (s_stacks[i].tid != tid) continue;
                        for (int d = 0; d + 1 < s_stacks[i].n; d++) {
                            DWORD64 disp = 0;
                            const char *name = "?";
                            int k;
                            memset(buf, 0, sizeof buf);
                            sym->SizeOfStruct = sizeof(SYMBOL_INFO);
                            sym->MaxNameLen = 255;
                            if (SymFromAddr(proc, s_stacks[i].pc[d], &disp, sym))
                                name = sym->Name;
                            if (strcmp(name, fn)) continue;
                            name = "?";
                            memset(buf, 0, sizeof buf);
                            sym->SizeOfStruct = sizeof(SYMBOL_INFO);
                            sym->MaxNameLen = 255;
                            if (SymFromAddr(proc, s_stacks[i].pc[d + 1], &disp, sym))
                                name = sym->Name;
                            for (k = 0; k < nc && strcmp(fns[k].name, name); k++) {}
                            if (k == nc) {
                                if (nc == 4096) break;
                                strncpy(fns[nc].name, name, sizeof fns[nc].name - 1);
                                fns[nc].name[sizeof fns[nc].name - 1] = 0;
                                fns[nc].n = 0;
                                nc++;
                            }
                            fns[k].n++;
                            break;
                        }
                    }
                    qsort(fns, nc, sizeof fns[0], by_count);
                    fprintf(stderr, "[PROF] callers of %s:\n", fn);
                    for (int i = 0; i < nc && i < 12; i++)
                        fprintf(stderr, "[PROF]   %5.1f%% %s\n", 100.0 * fns[i].n / ns, fns[i].name);
                }
            }
        }
    }
    s_nstacks = 0;
}

/* NFL_PROF_STALL_DUMP=<file>: guest memory (64 MB from VA 0, unreadable pages
 * as zeros), then the APU's registers (128 KB). */
extern unsigned char *g_apu_ram_ptr;
extern void mcpx_apu_debug_state(FILE *regs);
static void stall_dump(void)
{
    const char *path = getenv("NFL_PROF_STALL_DUMP");
    static unsigned char page[4096];
    FILE *f = path && path[0] ? fopen(path, "wb") : NULL;
    if (f) {
        for (size_t va = 0; va < 0x4000000; va += sizeof page) {
            SIZE_T got = 0;
            memset(page, 0, sizeof page);
            ReadProcessMemory(GetCurrentProcess(), (char *)g_apu_ram_ptr + va, page, sizeof page, &got);
            fwrite(page, 1, sizeof page, f);
        }
    }
    mcpx_apu_debug_state(f);
    if (f) fclose(f);
}

static DWORD WINAPI prof_main(LPVOID arg)
{
    double first = 0, period = 0;
    const char *e = (const char *)arg;
    DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    ULONGLONG start = GetTickCount64(), next;
    int ticks = 0;

    /* NFL_PROF_STALL=<s>: sample nothing until no frame has been swapped for
     * <s> seconds (after the first 600), then profile once and end the
     * process: what every thread is doing when the game has stopped. */
    const char *stall = getenv("NFL_PROF_STALL");
    if (stall && atof(stall) > 0) {
        LONG last = 0;
        ULONGLONG since = GetTickCount64();
        for (;;) {
            LONG n = g_prof_swaps;
            Sleep(100);
            if (n != last || n < 600) {
                last = n;
                since = GetTickCount64();
            } else if (GetTickCount64() - since > (ULONGLONG)(atof(stall) * 1000)) {
                break;
            }
        }
        fprintf(stderr, "[PROF] no frame for %s s after swap %ld\n", stall, (long)last);
        stall_dump();
        start = GetTickCount64();
    }
    first = atof(e);
    if (strchr(e, ':')) period = atof(strchr(e, ':') + 1);
    next = start + (ULONGLONG)(first * 1000);
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(GetCurrentProcess(), NULL, TRUE);
    timeBeginPeriod(1);
    s_want_stacks = getenv("NFL_PROF_STACKS") != NULL;
    if (s_want_stacks)
        s_stacks = (Stack *)malloc(sizeof(Stack) * MAX_STACKS);
    if (!s_stacks)
        s_want_stacks = 0;
    const char *sw = getenv("NFL_PROF_STACKS");
    int gpu_only = sw && strcmp(sw, "gpu") == 0;
    /* NFL_PROF_STACKS=sleep: only samples sitting in NtDelayExecution (Sleep). */
    int sleep_only = sw && strcmp(sw, "sleep") == 0;
    DWORD64 sleep_pc = (DWORD64)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtDelayExecution");
    const char *sf = getenv("NFL_PROF_STACK_FROM");
    ULONGLONG stack_from = start + (ULONGLONG)((sf ? atof(sf) : 0) * 1000);
    /* NFL_PROF_HITCH=<ms>: keep only the samples since the last swap, and
     * report them when a frame (after the first 600) took longer than that. */
    const char *he = getenv("NFL_PROF_HITCH");
    double hitch = he ? atof(he) : 0;
    LONG hswap = g_prof_swaps;
    ULONGLONG hsince = GetTickCount64();
    if (hitch > 0) s_min_stacks = 15;
    for (;;) {
        if (hitch > 0 && g_prof_swaps != hswap) {
            double ms = (double)(GetTickCount64() - hsince);
            if (ms > hitch && hswap > 600) {
                fprintf(stderr, "[PROF] frame after swap %ld took %.0f ms\n", (long)hswap, ms);
                report(ms / 1000.0);
                if (s_want_stacks) report_stacks();
            }
            for (int i = 0; i < s_nthreads; i++) s_threads[i].total = 0, s_threads[i].npcs = 0;
            s_nstacks = 0;
            hswap = g_prof_swaps;
            hsince = GetTickCount64();
        }
        if ((ticks++ & (hitch > 0 ? 4095 : 255)) == 0) {           /* pick up new threads */
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            THREADENTRY32 te = { sizeof te };
            if (snap != INVALID_HANDLE_VALUE) {
                for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
                    if (te.th32OwnerProcessID == pid && te.th32ThreadID != self)
                        thread_slot(te.th32ThreadID);
                CloseHandle(snap);
            }
        }
        for (int i = 0; i < s_nthreads; i++) {
            CONTEXT c;
            if (SuspendThread(s_threads[i].h) == (DWORD)-1)
                continue;
            c.ContextFlags = CONTEXT_CONTROL;
            if (s_want_stacks)
                c.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(s_threads[i].h, &c)) {
                count_pc(&s_threads[i], c.Rip);
                if (s_want_stacks && s_nstacks < MAX_STACKS
                    && (!gpu_only || s_threads[i].tid == g_prof_gpu_tid)
                    && (!sleep_only || (c.Rip >= sleep_pc && c.Rip < sleep_pc + 32))
                    && GetTickCount64() >= stack_from)
                    unwind(&c, s_threads[i].tid);
            }
            ResumeThread(s_threads[i].h);
        }
        Sleep(1);
        if (hitch <= 0 && GetTickCount64() >= next) {
            report((GetTickCount64() - start) / 1000.0);
            if (s_want_stacks)
                report_stacks();
            if (stall && atof(stall) > 0) {
                fflush(stderr);
                TerminateProcess(GetCurrentProcess(), 3);
            }
            if (period <= 0)
                break;
            next = GetTickCount64() + (ULONGLONG)(period * 1000);
        }
    }
    return 0;
}

/* RECOMP_READ_STACK: the current thread's call stack by name. */
extern void (*g_xbox_read_stack_hook)(void);
void print_current_stack(void)
{
    static int sym_ready;
    void *pcs[32];
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
    HANDLE proc = GetCurrentProcess();
    USHORT n = RtlCaptureStackBackTrace(1, 32, pcs, NULL), i;
    if (!sym_ready) {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        SymInitialize(proc, NULL, TRUE);
        sym_ready = 1;
    }
    fprintf(stderr, "  [READ-STACK]");
    for (i = 0; i < n; ++i) {
        DWORD64 disp = 0;
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;
        if (SymFromAddr(proc, (DWORD64)pcs[i], &disp, sym))
            fprintf(stderr, " %s", sym->Name);
        else
            fprintf(stderr, " %p", pcs[i]);
    }
    fputc('\n', stderr);
}

void prof_start(void)
{
    if (getenv("RECOMP_READ_STACK"))
        g_xbox_read_stack_hook = print_current_stack;
    const char *e = getenv("NFL_PROF");
    if (e && *e)
        CreateThread(NULL, 0, prof_main, (LPVOID)e, 0, NULL);
}
