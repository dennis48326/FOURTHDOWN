/* A pixel shader of its own for each combiner setup, included by gfx_d3d11.c.
 *
 * ps_main interprets the NV2A's registers at every pixel (texture modes,
 * combiner words, a register file indexed at run time). At 3x resolution that
 * alone filled the graphics card in plain menu scenes (README, "The slow
 * pre-game scenes"). Here the same HLSL is compiled again with those words as
 * constants, so everything not used falls away. ps_main draws until the
 * setup's own shader is ready: a worker thread compiles them, and
 * nfl2k5_shaders.bin beside the exe keeps them for the next start.
 *
 * NFL_PS_SPEC=0: ps_main only. =2: compile at once, in the draw (the
 * self-tests do), and leave the file alone. =3: as 2, and draw everything a
 * second time with ps_main into a target of its own; [PSCMP] lines compare the
 * two pictures every 30 frames (ps_compare.inc; without antialiasing). */
typedef struct {
    uint32_t flags;                      /* 1 rc_on, 2 DOT_ZW entry */
    uint32_t alpha_func, control, stage_program, final0, final1, dotstage, kinds;
    uint32_t cicw[8], aicw[8], cocw[8], aocw[8];
} PsKey;
typedef struct { PsKey key; ID3D11PixelShader *volatile ps; } PsEntry;

#define PS_MAX 1024
static PsEntry s_pse[PS_MAX];
static volatile LONG s_npse;             /* entries whose key is filled in */
static int      s_ps_mode;
static HANDLE   s_ps_wake;
static FILE    *s_ps_file;
static volatile LONG s_ps_compiled;

static ID3DBlob *ps_spec_compile(const PsKey *k)
{
    static const char *const tail = "";
    size_t cap = sizeof k_hlsl + 4096, n = 0;
    char *src = (char *)malloc(cap);
    ID3DBlob *code = NULL, *err = NULL;
    const uint32_t *w[4] = { k->cicw, k->aicw, k->cocw, k->aocw };
    static const char *const nm[4] = { "cicw", "aicw", "cocw", "aocw" };
    HRESULT hr;
    if (!src) return NULL;
#define PUT(...) n += (size_t)snprintf(src + n, cap - n, __VA_ARGS__)
    PUT("#define SPEC 1\nstatic const uint alpha_func = %u, rc_on = %u, control = %uu, stage_program = %uu;\n",
        k->alpha_func, k->flags & 1, k->control, k->stage_program);
    PUT("static const uint final0 = %uu, final1 = %uu, pad0 = 0, dotstage = %uu;\n",
        k->final0, k->final1, k->dotstage);
    for (int i = 0; i < 4; i++)
        PUT("static const uint4 %s[2] = { uint4(%uu,%uu,%uu,%uu), uint4(%uu,%uu,%uu,%uu) };\n", nm[i],
            w[i][0], w[i][1], w[i][2], w[i][3], w[i][4], w[i][5], w[i][6], w[i][7]);
    PUT("static const float2 tkind[4] = {");
    for (int i = 0; i < 4; i++)
        PUT("%sfloat2(%u,%u)", i ? "," : "", (k->kinds >> (i * 4)) & 1, (k->kinds >> (i * 4 + 1)) & 3);
    PUT("};\n#line 1\n%s%s", k_hlsl, tail);
#undef PUT
    hr = D3DCompile(src, n, "nfl2k5_spec", NULL, NULL, (k->flags & 2) ? "ps_main_zw" : "ps_main",
                    "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[PSSPEC] compile failed 0x%08lX: %s\n", (unsigned long)hr,
                err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
        code = NULL;
    }
    if (err) ID3D10Blob_Release(err);
    free(src);
    return code;
}

static void ps_spec_build(PsEntry *e)
{
    double t0 = qpc_now();
    ID3DBlob *code = ps_spec_compile(&e->key);
    ID3D11PixelShader *ps = NULL;
    if (!code)
        return;                          /* ps_main keeps drawing it */
    ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code),
                                   ID3D10Blob_GetBufferSize(code), NULL, &ps);
    if (s_ps_file) {
        uint32_t len = (uint32_t)ID3D10Blob_GetBufferSize(code);
        fwrite(&e->key, sizeof e->key, 1, s_ps_file);
        fwrite(&len, 4, 1, s_ps_file);
        fwrite(ID3D10Blob_GetBufferPointer(code), 1, len, s_ps_file);
        fflush(s_ps_file);
    }
    ID3D10Blob_Release(code);
    InterlockedExchangePointer((void *volatile *)&e->ps, ps);
    InterlockedIncrement(&s_ps_compiled);
    if (getenv("NFL_FRAME_LOG"))
        fprintf(stderr, "[PSSPEC] %u: setup %d (stages %u prog %05X) compiled in %.0f ms\n", s_frame,
                (int)(e - s_pse), e->key.control & 0xFF, e->key.stage_program, (qpc_now() - t0) * 1e3);
}

/* The file: a hash of the HLSL, then {key, length, bytecode}. Another hash:
 * started afresh. A record cut short ends the list and is written over. */
static void ps_spec_open(void)
{
    wchar_t path[MAX_PATH + 32], *s;
    uint64_t want = 14695981039346656037ull, got = 0;
    long good = 8;
    for (const char *p = k_hlsl; *p; p++) want = (want ^ (uint8_t)*p) * 1099511628211ull;
    want ^= sizeof(PsKey) + ((uint64_t)D3D_COMPILER_VERSION << 32);
    GetModuleFileNameW(NULL, path, MAX_PATH);
    s = wcsrchr(path, L'\\');
    wcscpy_s(s ? s + 1 : path, 30, L"nfl2k5_shaders.bin");
    s_ps_file = _wfsopen(path, L"r+b", _SH_DENYWR);
    if (s_ps_file && fread(&got, 8, 1, s_ps_file) == 1 && got == want) {
        PsKey k; uint32_t len;
        while (s_npse < PS_MAX && fread(&k, sizeof k, 1, s_ps_file) == 1
               && fread(&len, 4, 1, s_ps_file) == 1 && len && len < 1u << 20) {
            void *code = malloc(len);
            ID3D11PixelShader *ps = NULL;
            if (!code || fread(code, 1, len, s_ps_file) != len
                || FAILED(ID3D11Device_CreatePixelShader(s_dev, code, len, NULL, &ps))) {
                free(code);
                break;
            }
            free(code);
            s_pse[s_npse].key = k;
            s_pse[s_npse].ps = ps;
            s_npse++;
            good = ftell(s_ps_file);
        }
        fseek(s_ps_file, good, SEEK_SET);
        _chsize_s(_fileno(s_ps_file), good);
    } else {
        if (s_ps_file) fclose(s_ps_file);
        s_ps_file = _wfsopen(path, L"wb", _SH_DENYWR);   /* NULL: another copy has it */
        if (s_ps_file) { fwrite(&want, 8, 1, s_ps_file); fflush(s_ps_file); }
    }
    fprintf(stderr, "[GFX] %ld combiner shaders from nfl2k5_shaders.bin%s\n", (long)s_npse,
            s_ps_file ? "" : " (not writable: in use?)");
}

static DWORD WINAPI ps_spec_thread(void *arg)
{
    LONG done = (LONG)(INT_PTR)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        while (done < s_npse) ps_spec_build(&s_pse[done++]);
        WaitForSingleObject(s_ps_wake, INFINITE);
    }
}

static void ps_spec_init(void)
{
    const char *e = getenv("NFL_PS_SPEC");
    s_ps_mode = e ? atoi(e) : (getenv("NFL_BUMP_SELFTEST") || getenv("NFL_GAMMA_SELFTEST")) ? 2 : 1;
    if (s_ps_mode != 1) return;
    ps_spec_open();
    s_ps_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    CloseHandle(CreateThread(NULL, 0, ps_spec_thread, (void *)(INT_PTR)s_npse, 0, NULL));
}

/* The shader for these constants, or generic. */
static ID3D11PixelShader *ps_for(const DrawConstants *c, int zw, ID3D11PixelShader *generic)
{
    static LONG last;
    PsKey k;
    uint32_t n = c->control & 0xFF;
    LONG i, cnt = s_npse;
    if (s_ps_mode <= 0 || c->pad0)
        return generic;
    memset(&k, 0, sizeof k);
    k.flags = (c->rc_on ? 1u : 0u) | (zw ? 2u : 0u);
    k.alpha_func = c->alpha_func;
    k.stage_program = c->stage_program;
    for (int st = 0; st < 4; st++)
        k.kinds |= ((c->tex_scale[st][2] != 0 ? 1u : 0u) | (uint32_t)c->tex_scale[st][3] << 1) << (st * 4);
    if (c->rc_on) {
        k.control = c->control; k.final0 = c->final0; k.final1 = c->final1; k.dotstage = c->dotstage;
        for (uint32_t s = 0; s < n && s < 8; s++) {
            k.cicw[s] = c->color_icw[s]; k.aicw[s] = c->alpha_icw[s];
            k.cocw[s] = c->color_ocw[s]; k.aocw[s] = c->alpha_ocw[s];
        }
    }
    if (last < cnt && !memcmp(&s_pse[last].key, &k, sizeof k))
        i = last;
    else
        for (i = 0; i < cnt && memcmp(&s_pse[i].key, &k, sizeof k); i++) {}
    if (i == cnt) {
        if (cnt == PS_MAX) return generic;
        s_pse[cnt].key = k;
        InterlockedExchange(&s_npse, cnt + 1);
        if (s_ps_mode >= 2) ps_spec_build(&s_pse[cnt]);
        else SetEvent(s_ps_wake);
    }
    last = i;
    return s_pse[i].ps ? s_pse[i].ps : generic;
}
