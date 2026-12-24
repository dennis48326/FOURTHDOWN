/* sub_000FDBC0 written by hand, included by d3d_hle.c.
 *
 * The game fills two lighting cube maps (diffuse and specular) when a scene is
 * set up: for every texel of six faces a direction, a dot product and a power
 * for each light, all on the x87, then a general SetPixel. Recompiled, one call
 * took 120 ms, in one frame. This is the same arithmetic: the title has the
 * x87 at 53 bits here (control word 023F), so doubles, rounded to float where
 * the original stores one. The texels are the original's to the bit.
 *
 * NFL_CUBE=0: the recompiled function. =2: both, compared ([CUBE] lines). */
extern void sub_000FDBC0_gen(void);

typedef struct { float col[4], dir[4], diff, exp, spec, pad[5]; } CubeLight;  /* 0x40 bytes */

static float cube_f(uint32_t va) { float f; memcpy(&f, (const void *)XBOX_PTR(va), 4); return f; }

typedef struct {
    int n, lights;
    float scale;
    const CubeLight *l;
    float l38, l34, l30, l2c, l28, l24;                  /* log2 */
    float e20, e1c, e18, e14, e10, e0c;                  /* exp2 */
} CubeJob;

/* The title's pow (sub_00021040): rational log2 and exp2. */
static float cube_pow(const CubeJob *j, float b, float e)
{
    union { float f; uint32_t u; } m, r;
    double p, q, f, v;
    float t, d;
    int32_t n;
    if (b < 0) { r.u = 0xFFC00000u; return r.f; }
    if (e == 0) return 1.0f;
    if (b == 0) return 0.0f;
    m.f = b;
    n = (int32_t)((m.u >> 23) & 0xFF) - 0x7F;
    m.u = (m.u & 0xBFFFFFFFu) | 0x3F800000u;
    p = ((double)m.f * j->l38 - j->l34) * m.f - j->l30;
    q = (((double)m.f * j->l2c + j->l28) * m.f + j->l24) * m.f + 1.0;
    t = (float)((p / q + n) * e);
    if (t <= j->e20) return 0.0f;
    n = _mm_cvttss_si32(_mm_set_ss(t));
    f = (double)t - n;
    if (f < 0) f = -f;
    d = (float)((j->e1c * f + j->e18) * f + 1.0);
    v = f * ((j->e14 * f + j->e10) * f - j->e0c) + 1.0;
    r.f = (float)(t < 0 ? v / d : d / v);
    r.u = (((uint32_t)n << 23) + r.u) & 0x7FFFFFFFu;
    return r.f;
}

static uint32_t cube_byte(float v)
{
    int32_t i = _mm_cvttss_si32(_mm_set_ss((float)(v < 0 ? v - 0.5 : v + 0.5)));
    return (uint32_t)(i > 255 ? 255 : i) & 0xFF;
}

static uint32_t cube_argb(const float *c, float a)
{
    return cube_byte(a * 255.0f) << 24 | cube_byte(c[0] * 255.0f) << 16
         | cube_byte(c[1] * 255.0f) << 8 | cube_byte(c[2] * 255.0f);
}

static float cube_dot(const float *d, const CubeLight *l)
{
    return (float)((double)d[1] * l->dir[1] + (double)d[0] * l->dir[0] + (double)d[2] * l->dir[2]);
}

static void cube_texel(const CubeJob *j, int face, int y, int x, uint32_t out[2])
{
    float a = (float)((double)((float)x * j->scale) - 0.5), b = (float)((double)((float)y * j->scale) - 0.5);
    float d[3], s, r, dot, diff, spec, dc[3] = { 0 }, sc[3] = { 0 };
    const CubeLight *l = j->l;
    switch (face) {
    case 0:  d[0] = 0.5f;  d[1] = -b;    d[2] = -a;    break;
    case 1:  d[0] = -0.5f; d[1] = -b;    d[2] = a;     break;
    case 2:  d[0] = a;     d[1] = 0.5f;  d[2] = b;     break;
    case 3:  d[0] = a;     d[1] = -0.5f; d[2] = -b;    break;
    case 4:  d[0] = a;     d[1] = -b;    d[2] = 0.5f;  break;
    default: d[0] = -a;    d[1] = -b;    d[2] = -0.5f; break;
    }
    s = (float)((double)d[0] * d[0] + (double)d[1] * d[1] + (double)d[2] * d[2]);         /* never 0: one is 0.5 */
    r = _mm_cvtss_f32(_mm_rsqrt_ss(_mm_set_ss(s)));
    if (r != 0) r = (float)((1.0 / ((double)r * s) + r) * 0.5);
    d[0] *= r; d[1] *= r; d[2] *= r;                     /* w stays 0 */

    dot = cube_dot(d, l);
    if (!(dot > 0)) dot = 0;
    diff = dot * l->diff;
    spec = cube_pow(j, dot, l->exp) * l->spec;
    for (int i = 1; i < j->lights; i++) {
        float k, p;
        l = &j->l[i];
        dot = cube_dot(d, l);
        if (dot <= 0) continue;
        k = dot * l->diff;
        p = cube_pow(j, dot, l->exp) * l->spec;
        for (int c = 0; c < 3; c++) {
            dc[c] += l->col[c] * k;
            sc[c] += l->col[c] * p;
        }
    }
    out[0] = cube_argb(dc, diff);
    out[1] = cube_argb(sc, spec);
}

/* The title's texel address (sub_003CEED0) at level 0. */
static uint32_t cube_addr(uint32_t tex, int x, int y, int face)
{
    PUSH32(g_esp, 0);
    PUSH32(g_esp, face);
    PUSH32(g_esp, y);
    PUSH32(g_esp, x);
    PUSH32(g_esp, tex);
    PUSH32(g_esp, 0);
    sub_003CEED0();
    return g_eax;
}

/* A8R8G8B8, as the title's own converter (sub_003CE510) sees it? */
static int cube_is_argb(uint32_t tex)
{
    uint32_t fmt = (uint32_t)(int32_t)(int8_t)MEM8(tex + 0xD);
    static const uint32_t probe[3] = { 0x12345678u, 0x89ABCDEFu, 0xFFFFFFFFu };
    if (fmt == 0xB || fmt >= 0x7F) return 0;
    g_eax = fmt;
    PUSH32(g_esp, 0);
    sub_003CDAE0();
    if (g_eax != 32) return 0;
    for (int i = 0; i < 3; i++) {
        g_eax = probe[i];
        PUSH32(g_esp, fmt);
        PUSH32(g_esp, 0);
        sub_003CE510();
        if (g_eax != probe[i]) return 0;
    }
    return 1;
}

#define CUBE_MAX 256
void sub_000FDBC0(void)
{
    static int mode = -1;
    static uint32_t ax[2][6][CUBE_MAX], ay[2][6][CUBE_MAX];
    static uint32_t *keep;
    uint32_t light = g_ecx, tex[2], esp = g_esp;
    uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    double t0 = s_now_ms(), t1;
    CubeJob j;
    int ok;

    if (mode < 0) { const char *e = getenv("NFL_CUBE"); mode = e ? atoi(e) : 1; }
    j.n = (int)MEM32(0xBA2F1C);
    j.lights = (int)MEM32(light + 0x14);
    tex[0] = MEM32(0xBA2F20);
    tex[1] = MEM32(0xBA2F24);
    ok = mode && MEM32(0xBA2F18) && j.n > 0 && j.n <= CUBE_MAX && (g_fp_control_word & 0x300u) == 0x200u
         && cube_f(0x4E4180) == 0.0f && cube_f(0x4E4184) == 0.5f && cube_f(0x4E419C) == 1.0f;
    for (int t = 0; t < 2 && ok; t++)
        if (tex[t] && !cube_is_argb(tex[t])) ok = 0;
    /* Swizzled or linear, x and y add to the address separately. */
    for (int t = 0; t < 2 && ok; t++)
        for (int f = 0; f < 6 && tex[t] && ok; f++)
            for (int i = 0; i < j.n && ok; i++) {
                ax[t][f][i] = cube_addr(tex[t], i, 0, f);
                ay[t][f][i] = cube_addr(tex[t], 0, i, f);
                if (!ax[t][f][i] || !ay[t][f][i]) ok = 0;
                else ay[t][f][i] -= ax[t][f][0];
            }
    g_esp = esp; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ebp = ebp;
    g_ecx = light;
    if (!ok) {
        if (mode == 2) fprintf(stderr, "[CUBE] left to the original (n %d, fp control %04X, constants %g %g %g, formats %02X %02X)\n",
                               j.n, g_fp_control_word, cube_f(0x4E4180), cube_f(0x4E4184), cube_f(0x4E419C),
                               tex[0] ? MEM8(tex[0] + 0xD) : 0, tex[1] ? MEM8(tex[1] + 0xD) : 0);
        sub_000FDBC0_gen();
        return;
    }

    j.scale = 1.0f / (float)j.n;
    j.l = (const CubeLight *)XBOX_PTR(light + 0x20);
    j.l38 = cube_f(0x4E5C38); j.l34 = cube_f(0x4E5C34); j.l30 = cube_f(0x4E5C30);
    j.l2c = cube_f(0x4E5C2C); j.l28 = cube_f(0x4E5C28); j.l24 = cube_f(0x4E5C24);
    j.e20 = cube_f(0x4E5C20); j.e1c = cube_f(0x4E5C1C); j.e18 = cube_f(0x4E5C18);
    j.e14 = cube_f(0x4E5C14); j.e10 = cube_f(0x4E5C10); j.e0c = cube_f(0x4E5C0C);
    if (mode == 2 && !keep) keep = (uint32_t *)malloc(8u * 6 * CUBE_MAX * CUBE_MAX);
    for (int f = 0; f < 6; f++)
        for (int y = 0; y < j.n; y++)
            for (int x = 0; x < j.n; x++) {
                uint32_t c[2];
                cube_texel(&j, f, y, x, c);
                for (int t = 0; t < 2; t++)
                    if (tex[t]) MEM32(ax[t][f][x] + ay[t][f][y]) = c[t];
                if (mode == 2) memcpy(&keep[2 * ((f * j.n + y) * j.n + x)], c, 8);
            }
    t1 = s_now_ms();
    if (mode == 2) {
        unsigned bad = 0, all = 0;
        for (int f = 0; f < 6; f++)                      /* so a stale texel can't pass */
            for (int y = 0; y < j.n; y++)
                for (int x = 0; x < j.n; x++)
                    for (int t = 0; t < 2; t++)
                        if (tex[t]) MEM32(ax[t][f][x] + ay[t][f][y]) ^= 0xFFFFFFFFu;
        sub_000FDBC0_gen();
        for (int f = 0; f < 6; f++)
            for (int y = 0; y < j.n; y++)
                for (int x = 0; x < j.n; x++)
                    for (int t = 0; t < 2; t++) {
                        uint32_t want, got = keep[2 * ((f * j.n + y) * j.n + x) + t];
                        if (!tex[t]) continue;
                        want = MEM32(ax[t][f][x] + ay[t][f][y]);
                        all++;
                        if (want != got && bad++ < 8)
                            fprintf(stderr, "[CUBE] map %d face %d (%d,%d): %08X, original %08X\n",
                                    t, f, x, y, got, want);
                    }
        fprintf(stderr, "[CUBE] n %d, %d lights, %u texels, %u differ | %.1f ms, original %.1f ms\n",
                j.n, j.lights, all, bad, t1 - t0, s_now_ms() - t1);
        return;
    }
    if (frame_log())
        fprintf(stderr, "[CUBE] n %d, %d lights: %.1f ms\n", j.n, j.lights, t1 - t0);
    g_eax = (uint32_t)j.n;
    g_ecx = 1;
    g_esp += 4;
}
