/* NFL_PS_SPEC=3: ps_main's picture beside the dedicated shaders' (ps_spec.inc),
 * included by gfx_d3d11.c. Each target has a twin that gets the same clears and
 * draws with ps_main. A draw that reads a render target reads the first one. */
static struct { Target *t; ID3D11Texture2D *src, *tex, *dep; ID3D11RenderTargetView *rtv; ID3D11DepthStencilView *dsv; } s_pc[MAX_TARGETS];

static int pc_twin(Target *t)
{
    int i = (int)(t - s_targets);
    if (s_pc[i].src != t->tex) {
        D3D11_TEXTURE2D_DESC d;
        s_pc[i].src = t->tex;
        ID3D11Texture2D_GetDesc(t->tex, &d);
        ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &s_pc[i].tex);
        ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)s_pc[i].tex, NULL, &s_pc[i].rtv);
        ID3D11Texture2D_GetDesc(t->depth, &d);
        ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &s_pc[i].dep);
        ID3D11Device_CreateDepthStencilView(s_dev, (ID3D11Resource *)s_pc[i].dep, NULL, &s_pc[i].dsv);
        ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_pc[i].tex, (ID3D11Resource *)t->tex);
        ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_pc[i].dep, (ID3D11Resource *)t->depth);
    }
    return i;
}

static void pc_clear(Target *t, uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    int i;
    if (t->ms) return;
    i = pc_twin(t);
    if (flags & 0xF0) {
        float c[4];
        rgba_from_argb(argb, c);
        ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s_pc[i].rtv, c);
    }
    if (flags & 3)
        ID3D11DeviceContext_ClearDepthStencilView(s_ctx, s_pc[i].dsv,
            ((flags & 1) ? D3D11_CLEAR_DEPTH : 0) | ((flags & 2) ? D3D11_CLEAR_STENCIL : 0),
            (float)(zstencil >> 8) / 16777215.0f, (UINT8)zstencil);
}

/* Straight after the draw: everything but the target and shader is still set. */
static void pc_draw(Target *t, const Nv2aRenderState *rs, const Nv2aBatch *b)
{
    int i;
    if (t->ms) return;
    i = pc_twin(t);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_pc[i].rtv, rs->zeta_va ? s_pc[i].dsv : NULL);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_ps, NULL, 0);
    if (b->indices) ID3D11DeviceContext_DrawIndexed(s_ctx, b->index_count, 0, 0);
    else            ID3D11DeviceContext_Draw(s_ctx, b->count, 0);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &t->rtv, rs->zeta_va ? t->dsv : NULL);
}

static void pc_check(Target *t)
{
    static ID3D11Texture2D *st[2];
    static uint32_t sw, sh;
    D3D11_MAPPED_SUBRESOURCE m[2];
    unsigned diff = 0, big = 0, worst = 0;
    int i;
    if (!t || t->ms || s_frame % 30) return;
    i = pc_twin(t);
    if (sw != t->sw || sh != t->sh) {
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc(t->tex, &d);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (int k = 0; k < 2; k++) {
            if (st[k]) ID3D11Texture2D_Release(st[k]);
            ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &st[k]);
        }
        sw = t->sw; sh = t->sh;
    }
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)st[0], (ID3D11Resource *)t->tex);
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)st[1], (ID3D11Resource *)s_pc[i].tex);
    for (int k = 0; k < 2; k++)
        ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)st[k], 0, D3D11_MAP_READ, 0, &m[k]);
    for (uint32_t y = 0; y < sh; y++) {
        const uint8_t *a = (const uint8_t *)m[0].pData + y * m[0].RowPitch;
        const uint8_t *b = (const uint8_t *)m[1].pData + y * m[1].RowPitch;
        for (uint32_t x = 0; x < sw; x++, a += 4, b += 4) {
            unsigned w = 0;
            for (int c = 0; c < 3; c++) { unsigned v = (unsigned)abs(a[c] - b[c]); if (v > w) w = v; }
            diff += w != 0; big += w > 2; if (w > worst) worst = w;
        }
    }
    for (int k = 0; k < 2; k++) ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)st[k], 0);
    fprintf(stderr, "[PSCMP] %u: %u draws, %ld setups | pixels differing %u, by more than 2: %u, worst %u\n",
            s_frame, t->draws_this_frame, (long)s_npse, diff, big, worst);
}
