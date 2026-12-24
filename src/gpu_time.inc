/* The graphics card's own time, included by gfx_d3d11.c.
 *
 * NFL_GPU_TIME=1: a [GPUT] line for every frame: ms from its first draw to
 * its last (timestamps on the card), pixel shader runs in millions, draws.
 * With the card behind (presents blocking) that is the time it needs; with
 * the card waiting for work it includes the waits.
 * NFL_GPU_TIME=<ms>, 2 or more: also, for frames over that, the draws grouped
 * by combiner setup and target ([GPUD], the dearest first; at most one frame
 * in 15). NFL_GPU_SHOT=<prefix>: the window's picture then, <prefix><frame>.bmp.
 * Timing every draw costs a little itself. */
#define GT_SLOTS 6
#define GT_DRAWS 6000
typedef struct { uint64_t key; uint32_t prog, ctl, tex, tw, th, verts, blend, surf; char kind; } GtDraw;
typedef struct {
    ID3D11Query *dis, *t0, *t1, *ps;
    ID3D11Query *td[GT_DRAWS], *pd[GT_DRAWS];
    GtDraw d[GT_DRAWS];
    unsigned n, frame;
    int used, begun;
} GtSlot;
static GtSlot *s_gt;
static int s_gt_on = -1, s_gt_cur;
static double s_gt_over;
static unsigned s_gt_last;

static ID3D11Query *gt_query(D3D11_QUERY q)
{
    D3D11_QUERY_DESC d = {q, 0};
    ID3D11Query *o = NULL;
    ID3D11Device_CreateQuery(s_dev, &d, &o);
    return o;
}
#define GT_BEGIN(q) ID3D11DeviceContext_Begin(s_ctx, (ID3D11Asynchronous *)(q))
#define GT_END(q)   ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)(q))

static HRESULT gt_get(ID3D11Query *q, void *p, UINT n)
{
    HRESULT hr;
    while ((hr = ID3D11DeviceContext_GetData(s_ctx, (ID3D11Asynchronous *)q, p, n, 0)) == S_FALSE)
        SwitchToThread();
    return hr;
}

typedef struct { GtDraw d; double ms, px; unsigned n; } GtSum;
static int gt_cmp(const void *a, const void *b)
{
    double x = ((const GtSum *)a)->ms, y = ((const GtSum *)b)->ms;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void gt_report(GtSlot *g)
{
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
    D3D11_QUERY_DATA_PIPELINE_STATISTICS st;
    UINT64 a = 0, b = 0;
    double ms;
    g->used = 0;
    if (gt_get(g->dis, &dj, sizeof dj) != S_OK || gt_get(g->t0, &a, 8) != S_OK
        || gt_get(g->t1, &b, 8) != S_OK || gt_get(g->ps, &st, sizeof st) != S_OK || dj.Disjoint)
        return;
    ms = (double)(b - a) * 1e3 / (double)dj.Frequency;
    fprintf(stderr, "[GPUT] %u card %.2f ms, %.1f Mpixels, %u draws\n", g->frame, ms,
            (double)st.PSInvocations / 1e6, g->n);
    if (s_gt_over >= 2 && ms > s_gt_over && g->frame >= s_gt_last + 15) {
        static GtSum sum[512];
        unsigned n = 0;
        UINT64 prev = a;
        s_gt_last = g->frame;
        {
            const char *e = getenv("NFL_GPU_SHOT");
            if (e) { char path[300]; snprintf(path, sizeof path, "%s%u.bmp", e, s_frame); gfx_shot_next_frame(path); }
        }
        for (unsigned i = 0; i < g->n && i < GT_DRAWS; i++) {
            UINT64 t = prev; unsigned k;
            D3D11_QUERY_DATA_PIPELINE_STATISTICS dp;
            gt_get(g->td[i], &t, 8);
            gt_get(g->pd[i], &dp, sizeof dp);
            for (k = 0; k < n && (sum[k].d.key != g->d[i].key || sum[k].d.kind != g->d[i].kind); k++) {}
            if (k == n) {
                if (n == 512) { prev = t; continue; }
                memset(&sum[n], 0, sizeof sum[n]);
                sum[n++].d = g->d[i];
            } else
                sum[k].d.verts += g->d[i].verts;
            sum[k].ms += (double)(t - prev) * 1e3 / (double)dj.Frequency;
            sum[k].px += (double)dp.PSInvocations / 1e6;
            sum[k].n++;
            prev = t;
        }
        qsort(sum, n, sizeof sum[0], gt_cmp);
        for (unsigned k = 0; k < n && k < 12; k++)
            fprintf(stderr, "[GPUD] %u %c %.2f ms %.1f Mpx %u draws %u verts | stages %u prog %05X"
                    " blend %X surf %08X tex0 %08X %ux%u\n", g->frame, sum[k].d.kind, sum[k].ms,
                    sum[k].px, sum[k].n, sum[k].d.verts, sum[k].d.ctl & 0xFF, sum[k].d.prog,
                    sum[k].d.blend, sum[k].d.surf, sum[k].d.tex, sum[k].d.tw, sum[k].d.th);
    }
}

/* After a present: the next frame's queries. */
static void gt_frame_begin(void)
{
    GtSlot *g;
    if (s_gt_on < 0) {
        const char *e = getenv("NFL_GPU_TIME");
        s_gt_over = e ? atof(e) : 0;
        s_gt_on = s_gt_over > 0;
        if (s_gt_on) s_gt = (GtSlot *)calloc(GT_SLOTS, sizeof *s_gt);
        if (!s_gt) s_gt_on = 0;
    }
    if (!s_gt_on) return;
    s_gt_cur = (s_gt_cur + 1) % GT_SLOTS;
    g = &s_gt[s_gt_cur];
    if (g->used) gt_report(g);
    if (!g->dis) {
        g->dis = gt_query(D3D11_QUERY_TIMESTAMP_DISJOINT);
        g->t0 = gt_query(D3D11_QUERY_TIMESTAMP);
        g->t1 = gt_query(D3D11_QUERY_TIMESTAMP);
        g->ps = gt_query(D3D11_QUERY_PIPELINE_STATISTICS);
    }
    g->n = 0;
    g->frame = s_frame;
    g->begun = 0;
    GT_BEGIN(g->dis);
    g->used = 1;
}

/* Around a draw, clear or resolve: before it (once a frame it starts the
 * clock) and after it. */
static void gt_before(void)
{
    GtSlot *g;
    if (s_gt_on <= 0) return;
    g = &s_gt[s_gt_cur];
    if (!g->used) return;
    if (!g->begun) { GT_END(g->t0); GT_BEGIN(g->ps); g->begun = 1; }
    if (s_gt_over >= 2 && g->n < GT_DRAWS) {
        if (!g->pd[g->n]) {
            g->pd[g->n] = gt_query(D3D11_QUERY_PIPELINE_STATISTICS);
            g->td[g->n] = gt_query(D3D11_QUERY_TIMESTAMP);
        }
        GT_BEGIN(g->pd[g->n]);
    }
}

static void gt_after(const GtDraw *d)
{
    GtSlot *g;
    if (s_gt_on <= 0) return;
    g = &s_gt[s_gt_cur];
    if (!g->used) return;
    if (s_gt_over >= 2 && g->n < GT_DRAWS) {
        GT_END(g->pd[g->n]);
        GT_END(g->td[g->n]);
        g->d[g->n] = *d;
    }
    g->n++;
}

static void gt_after_kind(char kind, uint32_t surf)
{
    GtDraw d;
    memset(&d, 0, sizeof d);
    d.kind = kind; d.surf = surf; d.key = surf;
    gt_after(&d);
}

static void gt_frame_end(void)
{
    GtSlot *g;
    if (s_gt_on <= 0) return;
    g = &s_gt[s_gt_cur];
    if (!g->used) return;
    gt_before();
    if (s_gt_over >= 2 && g->n < GT_DRAWS) GT_END(g->pd[g->n]);
    GT_END(g->ps);
    GT_END(g->t1);
    GT_END(g->dis);
}
