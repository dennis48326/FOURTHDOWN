/*
 * Direct3D 11 back end for the toolkit's NV2A executor.
 *
 * NFL 2K5 writes NV2A commands itself (see d3d_hle.c). The executor
 * (xboxrecomp src/kernel/nv2a_pb_exec.c) decodes them: it transforms vertices
 * (fixed function, or vertex programs on the CPU), clips, and hands this file
 * triangle lists in surface pixels with render state and the stage-0
 * texture. Here they become D3D11 draws:
 *
 *   - one D3D11 render target (+ depth) per colour surface address the game
 *     draws into, so render-to-texture works: a texture whose address is a
 *     render target samples that target, not stale guest memory;
 *   - vertex shader: pixels + rhw back to clip space (perspective-correct
 *     texturing), depth scaled by the surface's SET_CLIP_MAX;
 *   - pixel shader: diffuse x texture, NV2A alpha test;
 *   - blend / depth / stencil / colour mask from NV2A's GL-style enums.
 *
 * The window and the gamepads are SDL3's; D3D11 draws into the window's HWND.
 * Everything runs on the thread that submits (the game's), so the window is
 * created and pumped there.
 *
 * The display gamma ramp (SetGammaRamp) is applied by the present blit.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "gfx_d3d11.h"
#include "pad_icons.h"
#include <io.h>
#include <share.h>
#include "nv2a_backend.h"

extern ptrdiff_t g_xbox_mem_offset;
extern void nfl_input_pump_event(const SDL_Event *e);   /* input_sdl.c */
extern void nfl_escape_to_launcher(void);               /* main.c */
extern void netplay_quit(void), netplay_frame(void);    /* netplay.inc */
extern void net_overlay(ID3D11Device *dev, ID3D11DeviceContext *ctx, int w, int h);     /* net_overlay.cpp */
extern int ticker_height(int h);                                                        /* ticker.cpp */
extern void ticker_draw(ID3D11Device *dev, ID3D11DeviceContext *ctx, int w, int h);

/* ── Device ────────────────────────────────────────────────────────────── */

static SDL_Window             *s_window;
static ID3D11Device           *s_dev;
static ID3D11DeviceContext    *s_ctx;
static IDXGISwapChain1        *s_swap;
static ID3D11RenderTargetView *s_back_rtv;
static ID3D11VertexShader     *s_vs, *s_blit_vs;
static ID3D11PixelShader      *s_ps, *s_ps_zw, *s_blit_ps, *s_copy_ps;
static ID3D11InputLayout      *s_layout;
static ID3D11Buffer           *s_vb, *s_cb, *s_ib;
static uint32_t                s_ib_pos;   /* bytes used this round (as s_vb_pos) */
static ID3D11SamplerState     *s_blit_sampler;
static uint32_t s_vb_pos;
static uint32_t s_disp_w = 640, s_disp_h = 480;
static uint32_t s_sc_w, s_sc_h;     /* the swap chain = the window's pixel size */
static int      s_ready;            /* gfx_init done (gfx_open may come first: the launcher) */
/* PC options (the launcher's, as environment variables; read at gfx_init):
 * NFL_MSAA=2|4|8 multisampled render targets, NFL_ANISO=2..16 anisotropic
 * filtering at least that for linearly minified textures, NFL_ASPECT=4:3 |
 * 16:9 | stretch for the picture in the window. */
static UINT     s_msaa = 1;
static UINT     s_aniso;
static float    s_aspect = 4.0f / 3.0f;   /* 0 = fill the window */
/* NFL_RENDER_SCALE=<n> | auto: every render target n times the game's size
 * (the game's coordinates stay its own: the viewport maps them). auto = the
 * smallest n whose picture is at least as tall as it is shown in the window. */
static uint32_t s_scale = 1;
static int      s_scale_auto;          /* follows the window (rescale_check) */
static int      s_cull = -1;
static int      s_window_clip = 1;  /* NFL_NO_WINDOW_CLIP=1 turns it off */
static uint8_t  s_gamma[3 * 256];
/* The display gamma ramp as a 256 x 1 RGBA8 texture (t8 of the blit). */
static ID3D11Texture2D          *s_gamma_tex;
static ID3D11ShaderResourceView *s_gamma_srv;
static volatile LONG             s_gamma_dirty = 1;

#define VB_BYTES (8u << 20)

static void fatal(const char *what, HRESULT hr)
{
    fprintf(stderr, "[GFX] %s failed: 0x%08lX\n", what, (unsigned long)hr);
    fflush(stderr);
    MessageBoxA(NULL, what, "NFL 2K5: Direct3D 11", MB_ICONERROR);
    ExitProcess(1);
}

/* ── Shaders ───────────────────────────────────────────────────────────── */

/* Per-draw constants. The combiner words are the NV097 registers as set
 * (Nv2aCombiner); colours are unpacked to r,g,b,a. Stage st's tex_scale is
 * (sx, sy, has_texture, kind): sx, sy turn the coordinate into a normalised one
 * (1 for swizzled / DXT textures, 1 / size for linear ones); kind 0 = 2D
 * (tex<st>), 1 = cube (cub<st>), 2 = volume (vol<st>). */
typedef struct {
    float inv_size[2];     /* 1 / surface width, height (real pixels) */
    float zscale;          /* 1 / SET_CLIP_MAX */
    float alpha_ref;       /* 0..1 */
    uint32_t alpha_func;   /* 0: off, else D3D11 comparison (1 never .. 8 always) */
    uint32_t rc_on;        /* combiners; else texel x diffuse from stage 0 */
    uint32_t control;      /* SET_COMBINER_CONTROL */
    uint32_t stage_program;
    uint32_t final0, final1, pad0;
    uint32_t dotstage;     /* dot mapping (4 bits a stage from 1) | input stages << 12 */
    uint32_t color_icw[8], alpha_icw[8], color_ocw[8], alpha_ocw[8];
    float factor0[8][4], factor1[8][4];
    float final_c0[4], final_c1[4], fog_color[4];
    float tex_scale[4][4];
    float bump_mat[4][4];  /* stage st: 00, 01, 10, 11 (Nv2aCombiner) */
    float bump_lum[4][4];  /* stage st: scale, offset, 0, 0 */
    float eye_vec[4];      /* SET_EYE_VECTOR, for DOT_RFLCT_SPEC_CONST */
} DrawConstants;

static const char k_hlsl[] =
"#ifdef SPEC\n"                       /* ps_spec.inc: these are constants */
"#define N(x) c_##x\n"
"#define LOOP [unroll]\n"
"#else\n"
"#define N(x) x\n"
"#define LOOP [loop]\n"
"#endif\n"
"cbuffer C : register(b0) {\n"
"  float2 inv_size; float zscale; float alpha_ref;\n"
"  uint N(alpha_func); uint N(rc_on); uint N(control); uint N(stage_program);\n"
"  uint N(final0); uint N(final1); uint N(pad0); uint N(dotstage);\n"
"  uint4 N(cicw)[2]; uint4 N(aicw)[2]; uint4 N(cocw)[2]; uint4 N(aocw)[2];\n"
"  float4 factor0[8]; float4 factor1[8];\n"
"  float4 final_c0; float4 final_c1; float4 fog_color;\n"
"  float4 tex_scale[4];\n"
"  float4 bump_mat[4]; float4 bump_lum[4]; float4 eye_vec;\n"
"};\n"
"#ifdef SPEC\n"
"float4 tsc(uint st) { return float4(tex_scale[st].xy, tkind[st]); }\n"
"#else\n"
"float4 tsc(uint st) { return tex_scale[st]; }\n"
"#endif\n"
"Texture2D tex0 : register(t0); SamplerState smp0 : register(s0);\n"
"Texture2D tex1 : register(t1); SamplerState smp1 : register(s1);\n"
"Texture2D tex2 : register(t2); SamplerState smp2 : register(s2);\n"
"Texture2D tex3 : register(t3); SamplerState smp3 : register(s3);\n"
"TextureCube cub0 : register(t4); TextureCube cub1 : register(t5);\n"
"TextureCube cub2 : register(t6); TextureCube cub3 : register(t7);\n"
"Texture3D vol0 : register(t9);  Texture3D vol1 : register(t10);\n"
"Texture3D vol2 : register(t11); Texture3D vol3 : register(t12);\n"
"/* Stage st's volume at normalised (s, t, r). */\n"
"float4 vol_at(uint st, float3 p, SamplerState sm) {\n"
"  if (st == 0) return vol0.Sample(sm, p);\n"
"  if (st == 1) return vol1.Sample(sm, p);\n"
"  if (st == 2) return vol2.Sample(sm, p);\n"
"  return vol3.Sample(sm, p);\n"
"}\n"
"struct VI { float4 p : POSITION; float4 d0 : COLOR0; float4 d1 : COLOR1;\n"
"            float4 t0 : TEXCOORD0; float4 t1 : TEXCOORD1; float4 t2 : TEXCOORD2;\n"
"            float4 t3 : TEXCOORD3; float fog : FOG; };\n"
"struct VO { float4 p : SV_Position; float4 d0 : COLOR0; float4 d1 : COLOR1;\n"
"            float4 t0 : TEXCOORD0; float4 t1 : TEXCOORD1; float4 t2 : TEXCOORD2;\n"
"            float4 t3 : TEXCOORD3; float fog : FOG; };\n"
"VO vs_main(VI i) {\n"
"  VO o; float w = i.p.w > 0 ? 1.0 / i.p.w : 1.0;\n"
"  float2 ndc = float2(i.p.x * inv_size.x * 2 - 1, 1 - i.p.y * inv_size.y * 2);\n"
"  float z = saturate(i.p.z * zscale);\n"
"  o.p = float4(ndc * w, z * w, w);\n"
"  o.d0 = saturate(i.d0); o.d1 = saturate(i.d1);\n"
"  o.t0 = i.t0; o.t1 = i.t1; o.t2 = i.t2; o.t3 = i.t3; o.fog = i.fog;\n"
"  return o;\n"
"}\n"
/* Texture stage fetch, nv2a_pb_exec.c rc_stage_fetch. */
"float4 stage(uint st, float4 c, Texture2D t, TextureCube cb, SamplerState sm) {\n"
"  uint mode = (stage_program >> (st * 5)) & 31;\n"
"  float4 sc = tsc(st);\n"
"  if (mode == 0) return float4(0, 0, 0, 1);\n"
"  if (mode == 4) return saturate(c);\n"
"  if (sc.z == 0) return float4(0, 0, 0, 1);\n"
"  if (mode == 1 || mode == 2) {\n"
"    float q = c.w != 0 ? c.w : 1;\n"
"    /* PROJECT3D: (s, t, r) / q; PROJECT2D on a volume reads r = 0. */\n"
"    if (sc.w == 2) return vol_at(st, float3(c.xy / q, mode == 2 ? c.z / q : 0), sm);\n"
"    return t.Sample(sm, c.xy / q * sc.xy);\n"
"  }\n"
"  if (mode == 3) return sc.w == 1 ? cb.Sample(sm, c.xyz) : t.Sample(sm, c.xy * sc.xy);\n"
"  return float4(0, 0, 0, 0);\n"
"}\n"
/* Dot-product stage modes (xemu psh.c): a stage dots its coordinate's x,y,z
 * with an earlier stage's texel, read as a vector by SET_DOT_RGBMAPPING
 * (xemu's sign1 / sign2 / sign3 of the byte x: 1 MINUS1_TO_1_D3D (x - 128) / 127,
 * 2 _GL two's complement (x +- 0.5) / 127.5, 3 two's complement x / 127; 0 and
 * the HILO modes as is). Three dots make a normal for a cube lookup, a
 * reflection or a 2D lookup; a DOT_PRODUCT stage itself reads zero. */
"float3 dotmap(float4 c, uint m) {\n"
"  float3 x = saturate(c.rgb) * 255;\n"
"  if (m == 1) return (x - 128) / 127;\n"
"  if (m == 2) return x >= 128 ? (x - 255.5) / 127.5 : (x + 0.5) / 127.5;\n"
"  if (m == 3) return x >= 128 ? (x - 256) / 127 : x / 127;\n"
"  if (m == 4) {\n"
"    float4 b = round(saturate(c) * 255);\n"
"    return float3((b.a * 256 + b.r) / 65535, (b.g * 256 + b.b) / 65535, 1);\n"
"  }\n"
"  return c.rgb;\n"
"}\n"
"float dot_of(uint st, float4 tc, float4 t[4]) {\n"
"  uint m = (dotstage >> ((st - 1) * 4)) & 7;\n"
"  uint src = (dotstage >> (12 + (st - 1) * 2)) & 3;\n"
"  return dot(tc.xyz, dotmap(t[src], m));\n"
"}\n"
"bool is_dot(uint m) { return m >= 9 && m <= 18 && m != 15 && m != 16; }\n"
"/* A three-dot lookup: the cube, or a 2D texture's s, t (as mode 3). */\n"
"float4 look3(uint st, float3 v, Texture2D t, TextureCube cb, SamplerState sm) {\n"
"  float4 sc = tsc(st);\n"
"  if (sc.z == 0) return float4(0, 0, 0, 1);\n"
"  return sc.w == 1 ? cb.Sample(sm, v) : t.Sample(sm, v.xy * sc.xy);\n"
"}\n"
"/* DPNDNT_AR (15) / _GB (16): the input texel's alpha, red / green, blue as\n"
" * s, t over the texture (0..1 whatever its layout). */\n"
"float4 dep(uint st, uint m, float4 t[4], Texture2D tx, SamplerState sm) {\n"
"  float4 in_ = t[(dotstage >> (12 + (st - 1) * 2)) & 3];\n"
"  if (tsc(st).z == 0) return float4(0, 0, 0, 1);\n"
"  return tx.Sample(sm, m == 15 ? in_.ar : in_.gb);\n"
"}\n"
"/* BRDF (8), nv2a_pb_exec.c case 8: eye texel t[st-2], light t[st-1], each\n"
" * as 16-bit (alpha:red, green:blue) / 65535 = (elevation, azimuth); a volume\n"
" * at (eye el., light el., eye az. - light az.), a 2D texture at the first two. */\n"
"float2 halves16(float4 c) {\n"
"  float4 b = round(saturate(c) * 255);\n"
"  return float2(b.a * 256 + b.r, b.g * 256 + b.b) / 65535;\n"
"}\n"
"float4 brdf(uint st, float4 e_, float4 l_, Texture2D tx, SamplerState sm) {\n"
"  float2 e = halves16(e_), l = halves16(l_);\n"
"  if (tsc(st).z == 0) return float4(0, 0, 0, 1);\n"
"  if (tsc(st).w == 2) return vol_at(st, float3(e.x, l.x, e.y - l.y), sm);\n"
"  return tx.Sample(sm, float2(e.x, l.x));\n"
"}\n"
"/* DOT_ZW (10): D3D's texm3x2depth, z / w of the last two dots, 1 for w 0. */\n"
"float zw_of(float z, float w) { return w != 0 ? saturate(z / w) : 1; }\n"
/* Bump-env modes 6 / 7 (xemu psh.c): (du, dv) = the input stage's blue and
 * green as signed bytes (sign3), through the stage's matrix, added to the
 * coordinate (no divide by q; texel units for linear textures, as the
 * coordinate is); 7 scales RGB by scale x red + offset. */
"float sign3(float x) { x = round(saturate(x) * 255); return x >= 128 ? (x - 256) / 127 : x / 127; }\n"
"float4 bump(uint st, float4 c, float4 t[4], Texture2D tx, SamplerState sm) {\n"
"  uint m = (stage_program >> (st * 5)) & 31;\n"
"  float4 in_ = t[(dotstage >> (12 + (st - 1) * 2)) & 3];\n"
"  float2 d = float2(sign3(in_.b), sign3(in_.g));\n"
"  float4 M = bump_mat[st];\n"
"  float2 uv = c.xy + float2(M.x * d.x + M.z * d.y, M.y * d.x + M.w * d.y);\n"
"  if (tsc(st).z == 0) return float4(0, 0, 0, 1);\n"
"  float4 r = tx.Sample(sm, uv * tsc(st).xy);\n"
"  if (m == 7) r.rgb *= bump_lum[st].x * in_.r + bump_lum[st].y;\n"
"  return r;\n"
"}\n"
"static float4 R[16];\n"
"float mapin(float x, uint b) {\n"
"  float p = max(x, 0);\n"
"  switch ((b >> 5) & 7) {\n"
"  case 0: return p;\n"
"  case 1: return 1 - saturate(x);\n"
"  case 2: return 2 * p - 1;\n"
"  case 3: return -2 * p + 1;\n"
"  case 4: return p - 0.5;\n"
"  case 5: return -p + 0.5;\n"
"  case 6: return x;\n"
"  default: return -x;\n"
"  }\n"
"}\n"
"float3 mapout(float3 x, uint m) {\n"
"  if (m == 0x08) return x - 0.5;\n"
"  if (m == 0x10) return x * 2;\n"
"  if (m == 0x18) return (x - 0.5) * 2;\n"
"  if (m == 0x20) return x * 4;\n"
"  if (m == 0x30) return x * 0.5;\n"
"  return x;\n"
"}\n"
"float3 rgbin(uint b) {\n"
"  float4 r = R[b & 15]; float3 v = (b & 0x10) ? r.aaa : r.rgb;\n"
"  return float3(mapin(v.x, b), mapin(v.y, b), mapin(v.z, b));\n"
"}\n"
"float ain(uint b) { float4 r = R[b & 15]; return mapin((b & 0x10) ? r.a : r.b, b); }\n"
"float4 combine(float4 v0, float4 v1, float fogf, float4 t[4]) {\n"
"  uint n = min(control & 0xFF, 8), flags = control >> 8;\n"
"  [unroll] for (uint k = 0; k < 16; k++) R[k] = 0;\n"
"  R[3] = float4(fog_color.rgb, fogf);\n"
"  R[4] = v0; R[5] = v1;\n"
"  R[8] = t[0]; R[9] = t[1]; R[10] = t[2]; R[11] = t[3];\n"
"  R[12].a = (stage_program & 31) ? t[0].a : 1;\n"
"  LOOP for (uint s = 0; s < n; s++) {\n"
"    uint icw = cicw[s >> 2][s & 3], ocw = cocw[s >> 2][s & 3];\n"
"    uint aicw_ = aicw[s >> 2][s & 3], aocw_ = aocw[s >> 2][s & 3];\n"
"    uint fl = ocw >> 12, afl = aocw_ >> 12;\n"
"    R[1] = factor0[(flags & 0x010) ? s : 0];\n"
"    R[2] = factor1[(flags & 0x100) ? s : 0];\n"
"    bool mux = (flags & 1) ? R[12].a >= 0.5 : (((uint)(R[12].a * 255)) & 1) != 0;\n"
"    float3 A = rgbin(icw >> 24), B = rgbin(icw >> 16), Cc = rgbin(icw >> 8), D = rgbin(icw);\n"
"    float aA = ain(aicw_ >> 24), aB = ain(aicw_ >> 16), aC = ain(aicw_ >> 8), aD = ain(aicw_);\n"
"    float3 pab = (fl & 2) ? dot(A, B).xxx : A * B;\n"
"    float3 pcd = (fl & 1) ? dot(Cc, D).xxx : Cc * D;\n"
"    float3 sum = (fl & 4) ? (mux ? pcd : pab) : pab + pcd;\n"
"    float3 ab = clamp(mapout(pab, fl & 0x38), -1, 1);\n"
"    float3 cd = clamp(mapout(pcd, fl & 0x38), -1, 1);\n"
"    float3 ms = clamp(mapout(sum, fl & 0x38), -1, 1);\n"
"    float apab = aA * aB, apcd = aC * aD;\n"
"    float asum = (afl & 4) ? (mux ? apcd : apab) : apab + apcd;\n"
"    float aab = clamp(mapout(apab.xxx, afl & 0x38).x, -1, 1);\n"
"    float acd = clamp(mapout(apcd.xxx, afl & 0x38).x, -1, 1);\n"
"    float ams = clamp(mapout(asum.xxx, afl & 0x38).x, -1, 1);\n"
"    uint d;\n"
"    d = (ocw >> 4) & 15; if (d) { R[d].rgb = ab; if (fl & 0x80) R[d].a = ab.b; }\n"
"    d = ocw & 15;        if (d) { R[d].rgb = cd; if (fl & 0x40) R[d].a = cd.b; }\n"
"    d = (ocw >> 8) & 15; if (d) R[d].rgb = ms;\n"
"    d = (aocw_ >> 4) & 15; if (d) R[d].a = aab;\n"
"    d = aocw_ & 15;        if (d) R[d].a = acd;\n"
"    d = (aocw_ >> 8) & 15; if (d) R[d].a = ams;\n"
"    R[0] = 0;\n"
"  }\n"
"  float4 o;\n"
"  if (final0 || final1) {\n"
"    uint ff = final1 & 0xFF;\n"
"    R[1] = final_c0; R[2] = final_c1;\n"
"    float3 a = (ff & 0x40) ? 1 - R[5].rgb : R[5].rgb;\n"
"    float3 b = (ff & 0x20) ? 1 - R[12].rgb : R[12].rgb;\n"
"    R[14] = float4((ff & 0x80) ? saturate(a + b) : a + b, 0);\n"
"    float3 E = rgbin(final1 >> 24), F = rgbin(final1 >> 16);\n"
"    R[15] = float4(E * F, 0);\n"
"    float3 A = rgbin(final0 >> 24), B = rgbin(final0 >> 16);\n"
"    float3 Cc = rgbin(final0 >> 8), D = rgbin(final0);\n"
"    o = float4(D + Cc * (1 - A) + B * A, ain(final1 >> 8));\n"
"  } else {\n"
"    o = R[12];\n"
"  }\n"
"  return saturate(o);\n"
"}\n"
"float4 ps_body(VO i, out float zw) {\n"
"  float4 t[4];\n"
"  zw = -1;\n"
"  t[0] = stage(0, i.t0, tex0, cub0, smp0);\n"
"  t[1] = 0; t[2] = 0; t[3] = 0;\n"
"  uint m1 = (stage_program >> 5) & 31, m2 = (stage_program >> 10) & 31;\n"
"  uint m3 = (stage_program >> 15) & 31;\n"
"  float d1 = 0, d2 = 0, d3 = 0;\n"
"  if (is_dot(m1)) d1 = dot_of(1, i.t1, t);\n"
"  else if (m1 == 6 || m1 == 7) t[1] = bump(1, i.t1, t, tex1, smp1);\n"
"  else if (m1 == 15 || m1 == 16) t[1] = dep(1, m1, t, tex1, smp1);\n"
"  else t[1] = stage(1, i.t1, tex1, cub1, smp1);\n"
"  if (is_dot(m2)) {\n"
"    d2 = dot_of(2, i.t2, t);\n"
"    if (m2 == 9) t[2] = tex2.Sample(smp2, float2(d1, d2) * tsc(2).xy);\n"
"    if (m2 == 10) zw = zw_of(d1, d2);\n"
"    if (m2 == 11) { d3 = dot_of(3, i.t3, t); t[2] = look3(2, float3(d1, d2, d3), tex2, cub2, smp2); }\n"
"  } else if (m2 == 8) t[2] = brdf(2, t[0], t[1], tex2, smp2);\n"
"  else if (m2 == 6 || m2 == 7) t[2] = bump(2, i.t2, t, tex2, smp2);\n"
"  else if (m2 == 15 || m2 == 16) t[2] = dep(2, m2, t, tex2, smp2);\n"
"  else t[2] = stage(2, i.t2, tex2, cub2, smp2);\n"
"  if (is_dot(m3)) {\n"
"    float3 n = float3(d1, d2, dot_of(3, i.t3, t));\n"
"    if (m3 == 10) zw = zw_of(d2, n.z);\n"
"    if (m3 == 13) t[3] = tsc(3).z == 0 ? float4(0, 0, 0, 1)\n"
"                       : tsc(3).w == 2 ? vol_at(3, n, smp3)\n"
"                       : tex3.Sample(smp3, n.xy * tsc(3).xy);\n"
"    if (m3 == 14) t[3] = look3(3, n, tex3, cub3, smp3);\n"
"    if (m3 == 12 || m3 == 18) {\n"
"      float3 e = m3 == 12 ? float3(i.t1.w, i.t2.w, i.t3.w) : eye_vec.xyz;\n"
"      float nn = dot(n, n);\n"
"      t[3] = look3(3, nn > 0 ? 2 * n * dot(n, e) / nn - e : -e, tex3, cub3, smp3);\n"
"    }\n"
"  } else if (m3 == 8) t[3] = brdf(3, t[1], t[2], tex3, smp3);\n"
"  else if (m3 == 6 || m3 == 7) t[3] = bump(3, i.t3, t, tex3, smp3);\n"
"  else if (m3 == 15 || m3 == 16) t[3] = dep(3, m3, t, tex3, smp3);\n"
"  else t[3] = stage(3, i.t3, tex3, cub3, smp3);\n"
"  float4 c;\n"
"  if (rc_on) c = combine(i.d0, i.d1, i.fog, t);\n"
"  else c = tsc(0).z != 0 ? i.d0 * t[0] : i.d0;\n"
"  if (pad0 == 1) return float4(t[0].rgb, 1);\n"
"  if (pad0 == 2) return float4(i.d0.rgb, 1);\n"
"  if (pad0 == 3) return float4(c.rgb, 1);\n"
"  if (pad0 == 4) return float4(c.aaa, 1);\n"
"  if (alpha_func) {\n"
"    float a = c.a, r = alpha_ref; bool ok = true;\n"
"    if      (alpha_func == 1) ok = false;\n"
"    else if (alpha_func == 2) ok = a <  r;\n"
"    else if (alpha_func == 3) ok = a == r;\n"
"    else if (alpha_func == 4) ok = a <= r;\n"
"    else if (alpha_func == 5) ok = a >  r;\n"
"    else if (alpha_func == 6) ok = a != r;\n"
"    else if (alpha_func == 7) ok = a >= r;\n"
"    if (!ok) discard;\n"
"  }\n"
"  return c;\n"
"}\n"
"float4 ps_main(VO i) : SV_Target { float zw; return ps_body(i, zw); }\n"
"/* For draws with a DOT_ZW stage only: writing SV_Depth turns off the early\n"
" * depth test, which every other draw keeps. */\n"
"float4 ps_main_zw(VO i, out float depth : SV_Depth) : SV_Target {\n"
"  float zw; float4 c = ps_body(i, zw);\n"
"  depth = zw >= 0 ? zw : i.p.z;\n"
"  return c;\n"
"}\n"
"struct BO { float4 p : SV_Position; float2 uv : TEXCOORD; };\n"
"BO blit_vs(uint id : SV_VertexID) {\n"
"  BO o; float2 t = float2((id << 1) & 2, id & 2);\n"
"  o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = t; return o;\n"
"}\n"
"/* The Xbox applies its gamma ramp to each 8-bit value at scan-out. Integer\n"
" * values read their entry exactly; a filtered value between two of them\n"
" * lerps between the two entries. */\n"
"Texture2D<float4> gamma_ramp : register(t8);\n"
"float gamma_of(float v, int ch) {\n"
"  float x = saturate(v) * 255.0; int i = (int)floor(x); int j = min(i + 1, 255);\n"
"  float a = gamma_ramp.Load(int3(i, 0, 0))[ch], b = gamma_ramp.Load(int3(j, 0, 0))[ch];\n"
"  return lerp(a, b, x - i);\n"
"}\n"
"/* A picture rendered larger than the window (NFL_RENDER_SCALE) is averaged\n"
" * over each window pixel's footprint (up to 4 x 4 bilinear taps), not\n"
" * point-skipped. At 1:1 this is the one tap it always was. */\n"
"float4 footprint(BO i) {\n"
"  float tw, th; tex0.GetDimensions(tw, th);\n"
"  float2 fp = float2(abs(ddx(i.uv.x)) * tw, abs(ddy(i.uv.y)) * th);\n"
"  int2 n = clamp((int2)ceil(fp - 0.01), 1, 4);\n"
"  float2 st = float2(ddx(i.uv.x), ddy(i.uv.y)) / n;\n"
"  float4 c = 0;\n"
"  for (int y = 0; y < n.y; y++)\n"
"    for (int x = 0; x < n.x; x++)\n"
"      c += tex0.SampleLevel(smp0, i.uv + st * (float2(x, y) + 0.5) - st * n * 0.5, 0);\n"
"  return c / (n.x * n.y);\n"
"}\n"
"float4 blit_ps(BO i) : SV_Target {\n"
"  float3 c = footprint(i).rgb;\n"
"  return float4(gamma_of(c.r, 0), gamma_of(c.g, 1), gamma_of(c.b, 2), 1);\n"
"}\n"
"/* A render target carried to a new size (the resolution following the\n"
" * window): colour and alpha as they are, no gamma. */\n"
"float4 copy_ps(BO i) : SV_Target { return footprint(i); }\n";

static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = D3DCompile(k_hlsl, sizeof(k_hlsl) - 1, "nfl2k5", NULL, NULL,
                            entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                            &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[GFX] %s: %s\n", entry,
                err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
        fatal("shader compile", hr);
    }
    if (err) ID3D10Blob_Release(err);
    return code;
}

/* ── Surfaces: one render target per colour address ───────────────────── */

typedef struct {
    uint32_t color_va, zeta_va;
    uint32_t w, h;                     /* the game's size (its coordinates) */
    uint32_t sw, sh;                   /* the textures' size: w, h x s_scale */
    ID3D11Texture2D          *tex;
    ID3D11RenderTargetView   *rtv;
    ID3D11ShaderResourceView *srv;
    ID3D11Texture2D          *depth;
    ID3D11DepthStencilView   *dsv;
    uint32_t draws_this_frame;
    /* Antialiasing (NFL_MSAA): rtv / dsv are on multisampled surfaces (ms and
     * depth); tex / srv hold the resolved picture, made again when something
     * reads it after a draw (target_resolve). */
    ID3D11Texture2D          *ms;
    int dirty;
} Target;

#define MAX_TARGETS 32
static Target s_targets[MAX_TARGETS];
static int    s_ntargets;
static uint32_t s_display_va;          /* the device's own colour surface */
static uint32_t s_display_bufs[3];     /* the buffers it rotates through */
static uint32_t s_ndisplay_bufs;

static int is_display_buffer(uint32_t va)
{
    for (uint32_t i = 0; i < s_ndisplay_bufs; i++)
        if (s_display_bufs[i] == va)
            return 1;
    return 0;
}

static void target_make(Target *t);

static Target *target_for(uint32_t color_va, uint32_t zeta_va, uint32_t w, uint32_t h)
{
    Target *t = NULL;
    HRESULT hr;

    for (int i = 0; i < s_ntargets; i++)
        if (s_targets[i].color_va == color_va) {
            t = &s_targets[i];
            if (t->w == w && t->h == h)
                return t;
            /* resized: rebuild below */
            if (t->rtv) ID3D11RenderTargetView_Release(t->rtv);
            if (t->srv) ID3D11ShaderResourceView_Release(t->srv);
            if (t->tex) ID3D11Texture2D_Release(t->tex);
            if (t->dsv) ID3D11DepthStencilView_Release(t->dsv);
            if (t->depth) ID3D11Texture2D_Release(t->depth);
            if (t->ms) ID3D11Texture2D_Release(t->ms);
            break;
        }
    if (!t) {
        if (s_ntargets == MAX_TARGETS) {
            fprintf(stderr, "[GFX] more than %d render targets; reusing the last\n",
                    MAX_TARGETS);
            return &s_targets[MAX_TARGETS - 1];
        }
        t = &s_targets[s_ntargets++];
        fprintf(stderr, "[GFX] new render target %08X (%ux%u, depth %08X)\n",
                color_va, w, h, zeta_va);
    }
    memset(t, 0, sizeof *t);
    t->color_va = color_va;
    t->zeta_va = zeta_va;
    t->w = w;
    t->h = h;
    target_make(t);
    return t;
}

static uint32_t s_frame;
#include "gpu_time.inc"

/* The textures of t at w, h x s_scale, cleared. */
static void target_make(Target *t)
{
    HRESULT hr;
    int shared = 0;
    t->sw = t->w * s_scale;
    t->sh = t->h * s_scale;
    t->ms = NULL;
    t->dirty = 0;
    {
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = t->sw; d.Height = t->sh; d.MipLevels = 1; d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        hr = ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &t->tex);
        if (FAILED(hr)) fatal("render target", hr);
        ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)t->tex, NULL, &t->srv);
        if (s_msaa > 1) {
            d.SampleDesc.Count = s_msaa;
            d.BindFlags = D3D11_BIND_RENDER_TARGET;
            hr = ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &t->ms);
            if (FAILED(hr)) fatal("multisampled render target", hr);
            ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)t->ms, NULL, &t->rtv);
            t->dirty = 1;
        } else {
            ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)t->tex, NULL, &t->rtv);
        }
        d.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        d.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        /* The display buffers share the device's one depth surface. */
        t->depth = NULL;
        for (int i = 0; is_display_buffer(t->color_va) && i < s_ntargets; i++) {
            Target *o = &s_targets[i];
            if (o != t && o->depth && o->sw == t->sw && o->sh == t->sh
                    && is_display_buffer(o->color_va)) {
                t->depth = o->depth;
                ID3D11Texture2D_AddRef(t->depth);
                shared = 1;
                break;
            }
        }
        if (!t->depth) {
            hr = ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &t->depth);
            if (FAILED(hr)) fatal("depth target", hr);
        }
        ID3D11Device_CreateDepthStencilView(s_dev, (ID3D11Resource *)t->depth, NULL, &t->dsv);
    }
    {
        float black[4] = {0, 0, 0, 1};
        ID3D11DeviceContext_ClearRenderTargetView(s_ctx, t->rtv, black);
        if (!shared)
            ID3D11DeviceContext_ClearDepthStencilView(s_ctx, t->dsv,
                D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    }
}

/* The picture of a multisampled target, before anything reads tex / srv. */
static void target_resolve(Target *t)
{
    if (t && t->ms && t->dirty) {
        gt_before();
        ID3D11DeviceContext_ResolveSubresource(s_ctx, (ID3D11Resource *)t->tex, 0,
                                               (ID3D11Resource *)t->ms, 0,
                                               DXGI_FORMAT_B8G8R8A8_UNORM);
        gt_after_kind('R', t->color_va);
        t->dirty = 0;
    }
}

static Target *target_by_va(uint32_t va)
{
    for (int i = 0; i < s_ntargets; i++)
        if (s_targets[i].color_va == va)
            return &s_targets[i];
    return NULL;
}

/* ── Textures: decoded from guest memory, cached by address + content ──── */

typedef struct {
    uint32_t offset, width, height, color, pitch;
    uint64_t hash;
    uint32_t last_used;
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
    uint64_t raw;          /* nv2a_backend_texture_hash of the guest bytes */
    uint32_t faces;        /* 6: a cube map (TextureCube view), else 1 */
    uint32_t palette;      /* P8 (0x0B): the palette's address, else 0 */
    uint32_t levels;       /* mip levels uploaded */
    int      sheet;        /* one of the game's button sheets (pad_icons.h), else 0 */
} TexEntry;

#define MAX_TEX 2048
static TexEntry  s_tex[MAX_TEX];
static int       s_ntex;
#define TEX_INDEX 4096
static uint32_t  s_tex_index[TEX_INDEX];   /* key -> s_tex entry it last hit */
static uint32_t  s_frame;
static uint32_t *s_decode;
static size_t    s_decode_cap;

static uint64_t fnv(const uint32_t *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

/* The same in four lanes, which do not wait on each other's multiply: a new
 * scene hashes 2-3 million texels in one frame. */
static uint64_t texel_hash(const uint32_t *p, size_t n)
{
    uint64_t l[4] = {1469598103934665603ull, 0x9E3779B97F4A7C15ull,
                     0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull};
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
        for (int k = 0; k < 4; k++) {
            uint64_t w;
            memcpy(&w, p + i + 2 * k, 8);
            l[k] = (l[k] ^ w) * 1099511628211ull;
            l[k] ^= l[k] >> 29;
        }
    for (; i < n; i++)
        l[0] = (l[0] ^ p[i]) * 1099511628211ull;
    return ((l[0] * 31 + l[1]) * 31 + l[2]) * 31 + l[3];
}

/* NFL_TRACE_D3D timing: seconds spent since the last frame report. */
static double s_t_decode, s_t_draw, s_t_present, s_t_frame;
static uint32_t s_n_decode;
static LARGE_INTEGER s_t_last;
/* NFL_FRAME_LOG: what a frame's texture misses cost, in seconds: decoding,
 * hashing the texels, creating, uploading; misses, those whose texels had
 * not changed, texels. [TEXF] on frames whose misses pass 3 ms. */
static struct { double dec, fnv, create, up; uint32_t n, same, texels; } s_tm;

static double qpc_now(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

/* Volume textures (FORMAT DIMENSIONALITY 3) as Texture3Ds: every level the
 * format names (width, height and depth halving, at least 1), decoded slice
 * by slice (nv2a_backend_decode_texture). A small cache of their own. */
typedef struct {
    uint32_t offset, width, height, depth, color, palette, levels, last_used;
    uint64_t raw;
    ID3D11Texture3D *tex;
    ID3D11ShaderResourceView *srv;
} VolEntry;
#define MAX_VOL 64
static VolEntry s_vol[MAX_VOL];

static ID3D11ShaderResourceView *volume_view(const Nv2aTexture *t)
{
    uint32_t pal = t->color == 0x0B ? t->palette : 0, d = t->depth ? t->depth : 1;
    uint32_t levels = 1, lv, m, top = 1, total = 0, at = 0;
    Nv2aTexture levels_tex = *t;
    VolEntry *e = NULL;
    uint32_t *buf;
    uint64_t h;
    if (!t->width || !t->height || t->width > 512 || t->height > 512 || d > 512)
        return NULL;
    m = t->width > t->height ? t->width : t->height;
    if (d > m) m = d;
    while (m > 1) { m >>= 1; top++; }
    if (t->normalized && t->levels > 1)
        levels = t->levels < top ? t->levels : top;
    levels_tex.levels = levels;
    h = nv2a_backend_texture_hash(&levels_tex);
    for (int i = 0; i < MAX_VOL; i++) {
        VolEntry *c = &s_vol[i];
        if (c->srv && c->offset == t->offset && c->width == t->width
                && c->height == t->height && c->depth == d && c->color == t->color
                && c->palette == pal && c->levels == levels) {
            e = c;
            if (h && c->raw == h) {
                c->last_used = s_frame;
                return c->srv;
            }
            break;
        }
    }
    for (lv = 0; lv < levels; lv++) {
        uint32_t lw = t->width >> lv, lh = t->height >> lv, ld = d >> lv;
        total += (lw ? lw : 1) * (lh ? lh : 1) * (ld ? ld : 1);
    }
    buf = (uint32_t *)malloc((size_t)total * 4);
    if (!buf)
        return NULL;
    for (lv = 0; lv < levels; lv++) {
        Nv2aTexture lt = *t;
        uint32_t lw = t->width >> lv, lh = t->height >> lv, ld = d >> lv;
        lt.offset += nv2a_backend_texture_level_offset(t, lv);
        lt.width = lw ? lw : 1; lt.height = lh ? lh : 1; lt.depth = ld ? ld : 1;
        lt.levels = 1;
        if (!nv2a_backend_decode_texture(&lt, buf + at)) {
            free(buf);
            return NULL;
        }
        at += lt.width * lt.height * lt.depth;
    }
    if (!e) {                          /* a free slot, else the least recently used */
        e = &s_vol[0];
        for (int i = 0; i < MAX_VOL; i++) {
            if (!s_vol[i].srv) { e = &s_vol[i]; break; }
            if (s_vol[i].last_used < e->last_used) e = &s_vol[i];
        }
        if (e->srv) ID3D11ShaderResourceView_Release(e->srv);
        if (e->tex) ID3D11Texture3D_Release(e->tex);
        memset(e, 0, sizeof *e);
        e->offset = t->offset; e->width = t->width; e->height = t->height; e->depth = d;
        e->color = t->color; e->palette = pal; e->levels = levels;
    }
    if (!e->tex) {
        D3D11_TEXTURE3D_DESC dd = {0};
        dd.Width = t->width; dd.Height = t->height; dd.Depth = d; dd.MipLevels = levels;
        dd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        dd.Usage = D3D11_USAGE_DEFAULT;
        dd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture3D(s_dev, &dd, NULL, &e->tex))
            || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)e->tex,
                                                            NULL, &e->srv))) {
            free(buf);
            if (e->tex) ID3D11Texture3D_Release(e->tex);
            memset(e, 0, sizeof *e);
            return NULL;
        }
    }
    for (lv = 0, at = 0; lv < levels; lv++) {
        uint32_t lw = t->width >> lv, lh = t->height >> lv, ld = d >> lv;
        lw = lw ? lw : 1; lh = lh ? lh : 1; ld = ld ? ld : 1;
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)e->tex, lv, NULL,
                                              buf + at, lw * 4, lw * lh * 4);
        at += lw * lh * ld;
    }
    free(buf);
    s_n_decode++;
    e->raw = h;
    e->last_used = s_frame;
    return e->srv;
}

/* NFL_TEX_STATS=1: every 600 frames, texture_view calls, cache entries
 * scanned and time spent. */
static struct { int on; uint32_t frame; uint64_t calls, scanned, ns, frames; } s_tvs = {-1};

static ID3D11ShaderResourceView *texture_view_body(const Nv2aTexture *t);

/* What to draw a cached texture with: itself, or for a sheet of buttons the
 * copy with the pictures for the controller in use, as many times larger as
 * the game is rendered (pad_icons.c). Made again when either changes. */
static uint32_t *s_pad_texels[PAD_SHEETS + 1];

static ID3D11ShaderResourceView *entry_view(TexEntry *e)
{
    static struct { ID3D11ShaderResourceView *srv; int style; uint32_t k; } made[PAD_SHEETS + 1];
    int style = e->sheet ? nfl_pad_icons() : NFL_ICONS_XBOX;
    if (style == NFL_ICONS_XBOX)
        return e->srv;
    if (made[e->sheet].style != style || made[e->sheet].k != s_scale) {
        D3D11_TEXTURE2D_DESC d = {0};
        D3D11_SUBRESOURCE_DATA init = {0};
        ID3D11Texture2D *tex = NULL;
        ID3D11ShaderResourceView *srv = NULL;
        d.Width = e->width * s_scale; d.Height = e->height * s_scale;
        uint32_t *px = (uint32_t *)malloc((size_t)d.Width * d.Height * 4);
        if (!px)
            return e->srv;
        pad_icons_draw(e->sheet, style, s_pad_texels[e->sheet], (int)e->width, (int)e->height, (int)s_scale, px);
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.Usage = D3D11_USAGE_IMMUTABLE;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        init.pSysMem = px; init.SysMemPitch = d.Width * 4;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &d, &init, &tex))) {
            ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tex, NULL, &srv);
            ID3D11Texture2D_Release(tex);
        }
        free(px);
        if (made[e->sheet].srv) ID3D11ShaderResourceView_Release(made[e->sheet].srv);
        made[e->sheet].srv = srv;
        made[e->sheet].style = style;
        made[e->sheet].k = s_scale;
    }
    return made[e->sheet].srv ? made[e->sheet].srv : e->srv;
}

static ID3D11ShaderResourceView *texture_view(const Nv2aTexture *t)
{
    ID3D11ShaderResourceView *v;
    double t0;
    if (s_tvs.on < 0)
        s_tvs.on = getenv("NFL_TEX_STATS") != NULL;
    if (!s_tvs.on)
        return texture_view_body(t);
    if (s_tvs.frame != s_frame) {
        s_tvs.frame = s_frame;
        if (++s_tvs.frames % 600 == 0) {
            fprintf(stderr, "[TEXVIEW] 600 frames: %.0f views/frame, %.0f entries scanned/frame,"
                    " %.3f ms/frame (%d entries)\n", s_tvs.calls / 600.0,
                    s_tvs.scanned / 600.0, s_tvs.ns / 600.0 / 1e3, s_ntex);
            s_tvs.calls = s_tvs.scanned = 0; s_tvs.ns = 0;
        }
    }
    t0 = qpc_now();
    s_tvs.calls++;
    v = texture_view_body(t);
    s_tvs.ns += (uint64_t)((qpc_now() - t0) * 1e6);
    return v;
}

static ID3D11ShaderResourceView *texture_view_body(const Nv2aTexture *t)
{
    if (t->volume)
        return volume_view(t);
    Target *rt;
    TexEntry *e = NULL;
    size_t n = (size_t)t->width * t->height;
    uint32_t faces = t->cube && t->width == t->height ? 6 : 1;
    uint32_t stride = faces > 1 ? nv2a_backend_texture_face_stride(t) : 0;
    uint64_t h, raw;
    /* One P8 texture is drawn with several palettes (a uniform in each
     * team's colours): each pairing is its own entry, or they evict each
     * other and every draw decodes again. */
    uint32_t pal = t->color == 0x0B ? t->palette : 0;
    /* Mip levels: a swizzled or DXT texture stores FORMAT's MIPMAP_LEVELS
     * one after another (nv2a_backend_texture_level_offset); all of them go
     * up, so the sampler's filter picks among them as the NV2A does. At
     * most down to 1x1. levels_tex = the texture as hashed (all levels). */
    uint32_t levels = 1, lv_texel[16], n_all = 0;
    Nv2aTexture levels_tex = *t;
    if (t->normalized && t->levels > 1) {
        uint32_t m = t->width > t->height ? t->width : t->height, top = 1;
        while (m > 1) { m >>= 1; top++; }
        levels = t->levels < top ? t->levels : top;
    }
    levels_tex.levels = levels;
    for (uint32_t lv = 0; lv < levels; lv++) {
        uint32_t lw = t->width >> lv, lh = t->height >> lv;
        lv_texel[lv] = n_all;
        n_all += (lw ? lw : 1) * (lh ? lh : 1);
    }

    /* NFL_TRACE_TEXSTATE: each distinct format / size / mip state once. */
    {
        static int on = -1;
        static uint64_t seen[512];
        static int nseen;
        if (on < 0) on = getenv("NFL_TRACE_TEXSTATE") != NULL;
        if (on && nseen < 512) {
            uint64_t k = fnv((const uint32_t[]){t->color, t->width, t->height, t->levels,
                                                t->filter, t->control0, t->cube}, 7);
            int i;
            for (i = 0; i < nseen && seen[i] != k; i++)
                ;
            if (i == nseen) {
                seen[nseen++] = k;
                fprintf(stderr, "[TEXSTATE] f%u %08X fmt %02X %ux%u levels %u filter %08X "
                        "ctl0 %08X cube %u\n", s_frame, t->offset, t->color, t->width,
                        t->height, t->levels, t->filter, t->control0, t->cube);
            }
        }
    }

    /* Render to texture: the colour surface the game drew into. */
    if ((rt = target_by_va(t->offset)) != NULL) {
        target_resolve(rt);
        return rt->srv;
    }

    if (!n || t->width > 4096 || t->height > 4096)
        return NULL;
    if ((size_t)n_all * faces > s_decode_cap) {
        free(s_decode);
        s_decode = malloc((size_t)n_all * faces * 4);
        s_decode_cap = s_decode ? (size_t)n_all * faces : 0;
        if (!s_decode) return NULL;
    }
    h = nv2a_backend_texture_hash(&levels_tex);
    for (uint32_t f = 1; h && f < faces; f++) {
        Nv2aTexture ft = levels_tex;
        uint64_t fh;
        ft.offset += f * stride;
        fh = nv2a_backend_texture_hash(&ft);
        h = fh ? (h ^ fh) * 1099511628211ull + f : 0;
    }
    /* The entry a key last hit, then the scan. A key (offset, size, format,
     * pitch, faces, palette, levels) has at most one entry, so the slot only
     * saves the walk; a stale slot fails the compare and the scan decides. */
    uint32_t slot = (t->offset >> 6 ^ t->offset >> 17 ^ pal >> 4 ^ t->width * 7u
                     ^ levels * 131u ^ faces) & (TEX_INDEX - 1);
    {
        TexEntry *c = s_tex_index[slot] < (uint32_t)s_ntex ? &s_tex[s_tex_index[slot]] : NULL;
        if (h && c && c->offset == t->offset && c->width == t->width && c->height == t->height
                && c->color == t->color && c->pitch == t->pitch && c->faces == faces
                && c->palette == pal && c->levels == levels && c->raw == h && c->srv) {
            c->last_used = s_frame;
            return entry_view(c);
        }
    }
    for (int i = 0; h && i < s_ntex; i++) {
        TexEntry *c = &s_tex[i];
        s_tvs.scanned++;
        if (c->offset == t->offset && c->width == t->width && c->height == t->height
                && c->color == t->color && c->pitch == t->pitch && c->faces == faces
                && c->palette == pal && c->levels == levels && c->raw == h && c->srv) {
            c->last_used = s_frame;
            s_tex_index[slot] = (uint32_t)i;
            return entry_view(c);
        }
    }
    raw = h;
    double t0 = qpc_now();
    int decoded = 1;
    for (uint32_t f = 0; decoded && f < faces; f++) {
        for (uint32_t lv = 0; decoded && lv < levels; lv++) {
            Nv2aTexture lt = *t;
            uint32_t lw = t->width >> lv, lh = t->height >> lv;
            lt.offset += f * stride + nv2a_backend_texture_level_offset(t, lv);
            lt.width = lw ? lw : 1;
            lt.height = lh ? lh : 1;
            lt.levels = 1;
            decoded = nv2a_backend_decode_texture(&lt, s_decode + (size_t)f * n_all
                                                  + lv_texel[lv]);
        }
    }
    s_t_decode += qpc_now() - t0;
    s_tm.dec += qpc_now() - t0;
    s_tm.n++;
    s_tm.texels += n_all * faces;
    s_n_decode++;
    if (!decoded) {
        static int said;
        if (said++ < 20)
            fprintf(stderr, "[GFX] texture %08X: format %X not decodable\n",
                    t->offset, t->color);
        return NULL;
    }
    t0 = qpc_now();
    h = texel_hash(s_decode, (size_t)n_all * faces);
    s_tm.fnv += qpc_now() - t0;
    /* NFL_DUMP_TEX=<dir>: each newly decoded 2D texture's top level as
     * <dir>\<offset>_<w>x<h>_<fmt>_l<levels>.bmp (finding which texture is which). */
    {
        static const char *dir = (const char *)-1;
        if (dir == (const char *)-1) dir = getenv("NFL_DUMP_TEX");
        if (dir && faces == 1) {
            char name[512];
            FILE *f;
            snprintf(name, sizeof name, "%s\\%08X_%ux%u_%02X_l%u.bmp", dir, t->offset,
                     t->width, t->height, t->color, levels);
            if ((f = fopen(name, "wb")) != NULL) {
                uint32_t w = t->width, hh = t->height, sz = w * hh * 4;
                uint8_t hd[54] = {'B', 'M'};
                *(uint32_t *)(hd + 2) = 54 + sz; *(uint32_t *)(hd + 10) = 54;
                *(uint32_t *)(hd + 14) = 40; *(int32_t *)(hd + 18) = (int32_t)w;
                *(int32_t *)(hd + 22) = -(int32_t)hh; *(uint16_t *)(hd + 26) = 1;
                *(uint16_t *)(hd + 28) = 32; *(uint32_t *)(hd + 34) = sz;
                fwrite(hd, 1, 54, f);
                fwrite(s_decode, 4, (size_t)w * hh, f);
                fclose(f);
            }
        }
    }
    /* NFL_CHECK_MIPS: per new mipmapped texture, how far each level is from
     * the 2x2 average of the one above (mean absolute difference per channel,
     * 0..255). A level read from the wrong place shows as a large number. */
    if (levels > 1) {
        static int on = -1;
        if (on < 0) on = getenv("NFL_CHECK_MIPS") != NULL;
        if (on) {
            fprintf(stderr, "[MIPS] %08X fmt %02X %ux%u x%u levels %u:", t->offset, t->color,
                    t->width, t->height, faces, levels);
            for (uint32_t lv = 1; lv < levels; lv++) {
                const uint32_t *up = s_decode + lv_texel[lv - 1], *lo = s_decode + lv_texel[lv];
                uint32_t uw = t->width >> (lv - 1), uh = t->height >> (lv - 1);
                uint32_t lw = t->width >> lv, lh = t->height >> lv;
                double sum = 0;
                uw = uw ? uw : 1; uh = uh ? uh : 1; lw = lw ? lw : 1; lh = lh ? lh : 1;
                for (uint32_t y = 0; y < lh; y++)
                    for (uint32_t x = 0; x < lw; x++)
                        for (int c = 0; c < 32; c += 8) {
                            uint32_t x0 = x * 2 < uw ? x * 2 : uw - 1, x1 = x * 2 + 1 < uw ? x * 2 + 1 : uw - 1;
                            uint32_t y0 = y * 2 < uh ? y * 2 : uh - 1, y1 = y * 2 + 1 < uh ? y * 2 + 1 : uh - 1;
                            double a = (((up[y0 * uw + x0] >> c) & 255) + ((up[y0 * uw + x1] >> c) & 255)
                                      + ((up[y1 * uw + x0] >> c) & 255) + ((up[y1 * uw + x1] >> c) & 255)) / 4.0;
                            double d = a - ((lo[y * lw + x] >> c) & 255);
                            sum += d < 0 ? -d : d;
                        }
                fprintf(stderr, " %.1f", sum / (lw * lh * 4.0));
            }
            fputc('\n', stderr);
        }
    }

    for (int i = 0; i < s_ntex; i++) {
        TexEntry *c = &s_tex[i];
        if (c->offset == t->offset && c->width == t->width && c->height == t->height
                && c->color == t->color && c->pitch == t->pitch && c->faces == faces
                && c->palette == pal && c->levels == levels) {
            e = c;
            break;
        }
    }
    {
        static int tr = -1;
        if (tr < 0) tr = getenv("NFL_TRACE_DECODE") != NULL;
        if (tr)
            fprintf(stderr, "[DEC] frame %u %08X fmt %02X %ux%u x%u pal %08X: %s\n",
                    s_frame, t->offset, t->color, t->width, t->height, faces,
                    t->palette, !e ? "new" : e->hash == h ? "same texels" : "changed");
    }
    if (e && e->hash == h) {
        s_tm.same++;
        e->last_used = s_frame;
        e->raw = raw;
        s_tex_index[slot] = (uint32_t)(e - s_tex);
        return entry_view(e);
    }
    if (!e) {
        if (s_ntex < MAX_TEX) {
            e = &s_tex[s_ntex++];
        } else {                       /* evict the least recently used */
            e = &s_tex[0];
            for (int i = 1; i < MAX_TEX; i++)
                if (s_tex[i].last_used < e->last_used)
                    e = &s_tex[i];
        }
        if (e->srv) ID3D11ShaderResourceView_Release(e->srv);
        if (e->tex) ID3D11Texture2D_Release(e->tex);
        memset(e, 0, sizeof *e);
        e->offset = t->offset; e->width = t->width; e->height = t->height;
        e->color = t->color; e->pitch = t->pitch; e->faces = faces;
        e->palette = pal;
        e->levels = levels;
    }
    int fresh = 0;
    t0 = qpc_now();
    if (!e->tex) {
        D3D11_TEXTURE2D_DESC d = {0};
        HRESULT hr;
        d.Width = t->width; d.Height = t->height; d.MipLevels = levels; d.ArraySize = faces;
        if (faces > 1) d.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        /* Made with its texels: a create and then an upload cost twice. */
        D3D11_SUBRESOURCE_DATA init[6 * 16];
        for (uint32_t f = 0; f < faces; f++)
            for (uint32_t lv = 0; lv < levels; lv++) {
                D3D11_SUBRESOURCE_DATA *q = &init[f * levels + lv];
                uint32_t lw = t->width >> lv;
                q->pSysMem = s_decode + (size_t)f * n_all + lv_texel[lv];
                q->SysMemPitch = (lw ? lw : 1) * 4;
                q->SysMemSlicePitch = 0;
            }
        hr = ID3D11Device_CreateTexture2D(s_dev, &d, init, &e->tex);
        if (FAILED(hr)) return NULL;
        ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)e->tex, NULL, &e->srv);
        fresh = 1;
    }
    s_tm.create += qpc_now() - t0;
    t0 = qpc_now();
    for (uint32_t f = 0; !fresh && f < faces; f++)
        for (uint32_t lv = 0; lv < levels; lv++) {
            uint32_t lw = t->width >> lv;
            ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)e->tex,
                                                  f * levels + lv, NULL,
                                                  s_decode + (size_t)f * n_all + lv_texel[lv],
                                                  (lw ? lw : 1) * 4, 0);
        }
    s_tm.up += qpc_now() - t0;
    e->hash = h;
    e->sheet = faces == 1 && levels == 1 && t->normalized ? pad_icons_sheet(h, t->width, t->height) : 0;
    if (e->sheet && !s_pad_texels[e->sheet] && (s_pad_texels[e->sheet] = (uint32_t *)malloc(n * 4)) != NULL)
        memcpy(s_pad_texels[e->sheet], s_decode, n * 4);
    if (e->sheet && !s_pad_texels[e->sheet])
        e->sheet = 0;
    e->raw = raw;
    e->last_used = s_frame;
    s_tex_index[slot] = (uint32_t)(e - s_tex);
    return entry_view(e);
}

/* ── State objects ─────────────────────────────────────────────────────── */

static D3D11_BLEND blend_factor(uint32_t gl)
{
    switch (gl) {
    case 0:      return D3D11_BLEND_ZERO;
    case 1:      return D3D11_BLEND_ONE;
    case 0x300:  return D3D11_BLEND_SRC_COLOR;
    case 0x301:  return D3D11_BLEND_INV_SRC_COLOR;
    case 0x302:  return D3D11_BLEND_SRC_ALPHA;
    case 0x303:  return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x304:  return D3D11_BLEND_DEST_ALPHA;
    case 0x305:  return D3D11_BLEND_INV_DEST_ALPHA;
    case 0x306:  return D3D11_BLEND_DEST_COLOR;
    case 0x307:  return D3D11_BLEND_INV_DEST_COLOR;
    case 0x308:  return D3D11_BLEND_SRC_ALPHA_SAT;
    case 0x8001: case 0x8003: return D3D11_BLEND_BLEND_FACTOR;
    case 0x8002: case 0x8004: return D3D11_BLEND_INV_BLEND_FACTOR;
    default:     return D3D11_BLEND_ONE;
    }
}

static D3D11_BLEND alpha_factor(uint32_t gl)
{
    /* D3D11 forbids colour factors in the alpha slots. */
    switch (gl) {
    case 0x300: return D3D11_BLEND_SRC_ALPHA;
    case 0x301: return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x306: return D3D11_BLEND_DEST_ALPHA;
    case 0x307: return D3D11_BLEND_INV_DEST_ALPHA;
    default:    return blend_factor(gl);
    }
}

static D3D11_BLEND_OP blend_op(uint32_t gl)
{
    switch (gl) {
    case 0x800A: return D3D11_BLEND_OP_SUBTRACT;
    case 0x800B: return D3D11_BLEND_OP_REV_SUBTRACT;
    case 0x8007: return D3D11_BLEND_OP_MIN;
    case 0x8008: return D3D11_BLEND_OP_MAX;
    default:     return D3D11_BLEND_OP_ADD;
    }
}

static D3D11_COMPARISON_FUNC compare(uint32_t gl)
{
    if (gl >= 0x200 && gl <= 0x207)
        return (D3D11_COMPARISON_FUNC)(D3D11_COMPARISON_NEVER + (gl - 0x200));
    return D3D11_COMPARISON_ALWAYS;
}

static D3D11_STENCIL_OP stencil_op(uint32_t gl)
{
    switch (gl) {
    case 0:      return D3D11_STENCIL_OP_ZERO;
    case 0x1E01: return D3D11_STENCIL_OP_REPLACE;
    case 0x1E02: return D3D11_STENCIL_OP_INCR_SAT;
    case 0x1E03: return D3D11_STENCIL_OP_DECR_SAT;
    case 0x150A: return D3D11_STENCIL_OP_INVERT;
    case 0x8507: return D3D11_STENCIL_OP_INCR;
    case 0x8508: return D3D11_STENCIL_OP_DECR;
    default:     return D3D11_STENCIL_OP_KEEP;
    }
}

/* Small caches keyed by the fields each state object depends on. */
typedef struct { uint32_t key[6]; ID3D11BlendState *obj; } BlendSlot;
typedef struct { uint32_t key[10]; ID3D11DepthStencilState *obj; } DepthSlot;
typedef struct { uint32_t key[4]; ID3D11RasterizerState *obj; } RasterSlot;
typedef struct { uint32_t key[4]; ID3D11SamplerState *obj; } SamplerSlot;
static BlendSlot   s_blend[64];   static int s_nblend;
static DepthSlot   s_depth[64];   static int s_ndepth;
static RasterSlot  s_raster[16];  static int s_nraster;
static SamplerSlot s_sampler[64]; static int s_nsampler;

static ID3D11BlendState *blend_state(const Nv2aRenderState *rs)
{
    uint32_t key[6] = { rs->blend_enable, rs->blend_src, rs->blend_dst,
                        rs->blend_eq, rs->color_mask, 0 };
    D3D11_BLEND_DESC d = {0};
    D3D11_RENDER_TARGET_BLEND_DESC *t = &d.RenderTarget[0];
    for (int i = 0; i < s_nblend; i++)
        if (!memcmp(s_blend[i].key, key, sizeof key))
            return s_blend[i].obj;
    t->BlendEnable = rs->blend_enable != 0;
    t->SrcBlend = blend_factor(rs->blend_src);
    t->DestBlend = blend_factor(rs->blend_dst);
    t->BlendOp = blend_op(rs->blend_eq);
    t->SrcBlendAlpha = alpha_factor(rs->blend_src);
    t->DestBlendAlpha = alpha_factor(rs->blend_dst);
    t->BlendOpAlpha = blend_op(rs->blend_eq);
    t->RenderTargetWriteMask =
        ((rs->color_mask & 0x00010000u) ? D3D11_COLOR_WRITE_ENABLE_RED : 0) |
        ((rs->color_mask & 0x00000100u) ? D3D11_COLOR_WRITE_ENABLE_GREEN : 0) |
        ((rs->color_mask & 0x00000001u) ? D3D11_COLOR_WRITE_ENABLE_BLUE : 0) |
        ((rs->color_mask & 0x01000000u) ? D3D11_COLOR_WRITE_ENABLE_ALPHA : 0);
    if (s_nblend == 64) s_nblend = 0;           /* crude, but bounded */
    if (s_blend[s_nblend].obj) ID3D11BlendState_Release(s_blend[s_nblend].obj);
    memcpy(s_blend[s_nblend].key, key, sizeof key);
    ID3D11Device_CreateBlendState(s_dev, &d, &s_blend[s_nblend].obj);
    return s_blend[s_nblend++].obj;
}

static ID3D11DepthStencilState *depth_state(const Nv2aRenderState *rs)
{
    uint32_t key[10] = { rs->depth_test_enable, rs->depth_func, rs->depth_write,
                         rs->stencil_enable, rs->stencil_func, rs->stencil_func_mask,
                         rs->stencil_write_mask, rs->stencil_fail, rs->stencil_zfail,
                         rs->stencil_zpass };
    D3D11_DEPTH_STENCIL_DESC d = {0};
    for (int i = 0; i < s_ndepth; i++)
        if (!memcmp(s_depth[i].key, key, sizeof key))
            return s_depth[i].obj;
    d.DepthEnable = rs->depth_test_enable || rs->depth_write;
    d.DepthFunc = rs->depth_test_enable ? compare(rs->depth_func) : D3D11_COMPARISON_ALWAYS;
    d.DepthWriteMask = rs->depth_write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    d.StencilEnable = rs->stencil_enable != 0;
    d.StencilReadMask = (UINT8)rs->stencil_func_mask;
    d.StencilWriteMask = (UINT8)rs->stencil_write_mask;
    d.FrontFace.StencilFunc = compare(rs->stencil_func);
    d.FrontFace.StencilFailOp = stencil_op(rs->stencil_fail);
    d.FrontFace.StencilDepthFailOp = stencil_op(rs->stencil_zfail);
    d.FrontFace.StencilPassOp = stencil_op(rs->stencil_zpass);
    d.BackFace = d.FrontFace;
    if (s_ndepth == 64) s_ndepth = 0;
    if (s_depth[s_ndepth].obj) ID3D11DepthStencilState_Release(s_depth[s_ndepth].obj);
    memcpy(s_depth[s_ndepth].key, key, sizeof key);
    ID3D11Device_CreateDepthStencilState(s_dev, &d, &s_depth[s_ndepth].obj);
    return s_depth[s_ndepth++].obj;
}

static ID3D11RasterizerState *raster_state(const Nv2aRenderState *rs)
{
    uint32_t key[4] = { s_cull ? rs->cull_enable : 0, rs->cull_face, rs->front_face,
                        s_window_clip && rs->window_clip };
    D3D11_RASTERIZER_DESC d = {0};
    for (int i = 0; i < s_nraster; i++)
        if (!memcmp(s_raster[i].key, key, sizeof key))
            return s_raster[i].obj;
    d.FillMode = D3D11_FILL_SOLID;
    d.CullMode = !key[0] ? D3D11_CULL_NONE
               : rs->cull_face == 0x404 ? D3D11_CULL_FRONT   /* GL_FRONT */
               : rs->cull_face == 0x405 ? D3D11_CULL_BACK    /* GL_BACK */
               : D3D11_CULL_NONE;                            /* FRONT_AND_BACK */
    d.FrontCounterClockwise = rs->front_face == 0x901;       /* GL_CCW */
    d.DepthClipEnable = FALSE;
    d.ScissorEnable = key[3] ? TRUE : FALSE;     /* the window clip (be_draw_body) */
    if (s_nraster == 16) s_nraster = 0;
    if (s_raster[s_nraster].obj) ID3D11RasterizerState_Release(s_raster[s_nraster].obj);
    memcpy(s_raster[s_nraster].key, key, sizeof key);
    ID3D11Device_CreateRasterizerState(s_dev, &d, &s_raster[s_nraster].obj);
    return s_raster[s_nraster++].obj;
}

static D3D11_TEXTURE_ADDRESS_MODE address(uint32_t nv)
{
    switch (nv) {
    case 2:  return D3D11_TEXTURE_ADDRESS_MIRROR;
    case 3:  case 5: return D3D11_TEXTURE_ADDRESS_CLAMP;
    case 4:  return D3D11_TEXTURE_ADDRESS_BORDER;
    default: return D3D11_TEXTURE_ADDRESS_WRAP;
    }
}

/* SET_TEXTURE_FILTER: MIN in bits 16-23 (1 BOX_LOD0, 2 TENT_LOD0,
 * 3 BOX_NEARESTLOD, 4 TENT_NEARESTLOD, 5 BOX_TENT_LOD, 6 TENT_TENT_LOD,
 * 7 CONVOLUTION_2D_LOD0; box = nearest texel, tent = bilinear, the second
 * word the mip filter), MAG in 24-27 (1 BOX, 2 TENT, 4 CONVOLUTION), the
 * LOD bias in 0-12: the XDK's D3D (0x42F5D0) stores trunc(bias x 256 + 0.5)
 * clamped to -0x1000..0xFFF, signed 5.8. CONTROL0: MAX_LOD_CLAMP bits 6-17,
 * MIN_LOD_CLAMP 18-29 (4.8), LOG_MAX_ANISO 4-5. Convolution is read as
 * bilinear (no 2D kernel here); 0 (never set) as the old trilinear. */
static ID3D11SamplerState *sampler_state(uint32_t addr_u, uint32_t addr_v, uint32_t addr_p,
                                         uint32_t filter, uint32_t control0)
{
    uint32_t key[4] = { addr_u | addr_p << 8, addr_v, filter, control0 };
    uint32_t mn = (filter >> 16) & 0xFF, mg = (filter >> 24) & 0xF;
    uint32_t aniso = (control0 >> 4) & 3;
    int min_lin = mn != 1 && mn != 3 && mn != 5, mag_lin = mg != 1;
    int mip_lin = mn == 0 || mn == 5 || mn == 6, lod0 = mn == 1 || mn == 2 || mn == 7;
    int bias = (int)((filter & 0x1FFF) ^ 0x1000) - 0x1000;
    D3D11_SAMPLER_DESC d = {0};
    for (int i = 0; i < s_nsampler; i++)
        if (!memcmp(s_sampler[i].key, key, sizeof key))
            return s_sampler[i].obj;
    if (getenv("NFL_OLD_TEX_FILTER")) {             /* the filter before mip levels */
        min_lin = mag_lin = mip_lin = 1;
        lod0 = 0; bias = 0; control0 = 0; aniso = 0;
    }
    d.Filter = (D3D11_FILTER)((min_lin ? 0x10 : 0) | (mag_lin ? 0x4 : 0) | (mip_lin ? 0x1 : 0));
    if (aniso && !lod0) {
        d.Filter = D3D11_FILTER_ANISOTROPIC;
        d.MaxAnisotropy = 1u << aniso;
    }
    /* NFL_ANISO (the launcher's option): at least that many taps wherever the
     * title minifies and magnifies linearly (not the game's point-sampled
     * textures, and not its single-level reads). */
    if (s_aniso > 1 && min_lin && mag_lin && !lod0 && d.MaxAnisotropy < s_aniso) {
        d.Filter = D3D11_FILTER_ANISOTROPIC;
        d.MaxAnisotropy = s_aniso;
    }
    d.AddressU = address(addr_u);
    d.AddressV = address(addr_v);
    d.AddressW = addr_p ? address(addr_p) : D3D11_TEXTURE_ADDRESS_WRAP;  /* volumes */
    d.MipLODBias = (float)bias / 256.0f;
    d.MinLOD = control0 ? (float)((control0 >> 18) & 0xFFF) / 256.0f : 0.0f;
    d.MaxLOD = control0 ? (float)((control0 >> 6) & 0xFFF) / 256.0f : D3D11_FLOAT32_MAX;
    if (d.MaxLOD < d.MinLOD)
        d.MaxLOD = d.MinLOD;
    if (lod0)
        d.MinLOD = d.MaxLOD = 0.0f;
    d.ComparisonFunc = D3D11_COMPARISON_NEVER;
    if (s_nsampler == 64) s_nsampler = 0;
    if (s_sampler[s_nsampler].obj) ID3D11SamplerState_Release(s_sampler[s_nsampler].obj);
    memcpy(s_sampler[s_nsampler].key, key, sizeof key);
    ID3D11Device_CreateSamplerState(s_dev, &d, &s_sampler[s_nsampler].obj);
    return s_sampler[s_nsampler++].obj;
}

/* ── Executor callbacks ────────────────────────────────────────────────── */

static Target *bind_surface(const Nv2aSurface *s, const Nv2aRenderState *rs)
{
    Target *t = target_for(s->color_va, rs ? rs->zeta_va : 0,
                           s->width ? s->width : s_disp_w,
                           s->height ? s->height : s_disp_h);
    D3D11_VIEWPORT vp = {0, 0, (float)t->sw, (float)t->sh, 0, 1};
    t->dirty = 1;
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &t->rtv,
                                           (rs && rs->zeta_va) || !rs ? t->dsv : NULL);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    return t;
}

static unsigned s_draws_frame = ~0u, s_draws_n;   /* draws so far this frame */

static int s_ps_mode;
static void pc_clear(Target *t, uint32_t flags, uint32_t argb, uint32_t zstencil);

static void be_clear(const Nv2aSurface *s, const Nv2aRenderState *rs,
                     uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    Target *t = bind_surface(s, rs);
    /* NFL_TRACE_CLEARS=<first>-<last>: each clear of those frames, after how
     * many draws of the frame. */
    {
        static int on = -1; static unsigned f0, f1;
        if (on < 0) {
            const char *e = getenv("NFL_TRACE_CLEARS");
            on = e && sscanf(e, "%u-%u", &f0, &f1) == 2;
        }
        if (on && s_frame >= f0 && s_frame <= f1)
            fprintf(stderr, "[CLEAR] f%u after draw %u surf %08X flags %02X argb %08X zs %08X\n",
                    s_frame, s_draws_frame == s_frame ? s_draws_n : 0, s->color_va, flags,
                    argb, zstencil);
    }
    gt_before();
    if (flags & 0xF0) {
        float c[4] = { ((argb >> 16) & 0xFF) / 255.0f, ((argb >> 8) & 0xFF) / 255.0f,
                       (argb & 0xFF) / 255.0f, (argb >> 24) / 255.0f };
        ID3D11DeviceContext_ClearRenderTargetView(s_ctx, t->rtv, c);
    }
    if (flags & 3) {
        UINT f = ((flags & 1) ? D3D11_CLEAR_DEPTH : 0) | ((flags & 2) ? D3D11_CLEAR_STENCIL : 0);
        float z = (float)(zstencil >> 8) / 16777215.0f;
        ID3D11DeviceContext_ClearDepthStencilView(s_ctx, t->dsv, f, z, (UINT8)zstencil);
    }
    if (s_ps_mode == 3) pc_clear(t, flags, argb, zstencil);
    gt_after_kind('C', s->color_va);
}

#include "ps_spec.inc"
static void rgba_from_argb(uint32_t c, float o[4]);
#include "ps_compare.inc"

typedef struct {
    float p[4], d0[4], d1[4], t[4][4], fog;
} GpuVertex;

static void rgba_from_argb(uint32_t c, float o[4])
{
    o[0] = ((c >> 16) & 0xFF) / 255.0f;
    o[1] = ((c >> 8) & 0xFF) / 255.0f;
    o[2] = (c & 0xFF) / 255.0f;
    o[3] = (c >> 24) / 255.0f;
}

static void be_draw_body(const Nv2aSurface *s, const Nv2aBatch *b);

static void be_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    /* The debug switches below read triangle lists: with one on, an indexed
     * batch is expanded first. */
    static int lists = -1;
    if (lists < 0)
        lists = getenv("NFL_CULL_STATS") || getenv("NFL_DUMP_DRAW") || getenv("NFL_PICK")
             || getenv("NFL_PICK_DUMP") || getenv("NFL_TRACE_DRAWS");
    if (lists && b->indices) {
        static Nv2aVertex *list;
        static uint32_t cap;
        Nv2aBatch c = *b;
        if (b->index_count > cap) {
            free(list);
            cap = b->index_count;
            list = (Nv2aVertex *)malloc(cap * sizeof *list);
            if (!list) { cap = 0; return; }
        }
        for (uint32_t i = 0; i < b->index_count; i++)
            list[i] = b->vertices[b->indices[i]];
        c.vertices = list;
        c.count = b->index_count;
        c.indices = NULL;
        c.index_count = 0;
        be_draw(s, &c);
        return;
    }
    if (s_draws_frame != s_frame) s_draws_frame = s_frame, s_draws_n = 0;
    s_draws_n++;
    /* NFL_CULL_STATS=<frame>: each draw's cull state and how its triangles
     * wind on screen (cw = clockwise with y down). */
    {
        static int on = -1; static unsigned cf;
        if (on < 0) {
            const char *e = getenv("NFL_CULL_STATS");
            on = e && sscanf(e, "%u", &cf) == 1;
        }
        if (on && s_frame == cf && b->state) {
            unsigned cw = 0, ccw = 0, flat = 1;
            for (uint32_t i = 0; i + 2 < b->count; i += 3) {
                const Nv2aVertex *v = &b->vertices[i];
                float area = (v[1].x - v[0].x) * (v[2].y - v[0].y)
                           - (v[1].y - v[0].y) * (v[2].x - v[0].x);
                if (area > 0) cw++; else if (area < 0) ccw++;
            }
            for (uint32_t i = 0; i < b->count; ++i)
                if (b->vertices[i].rhw != 1.0f) { flat = 0; break; }
            fprintf(stderr, "[CULLST] draw %u verts %u cull %u face %X front %X %s cw %u ccw %u t0 %08X\n",
                    s_draws_n, b->count, b->state->cull_enable, b->state->cull_face,
                    b->state->front_face, flat ? "2d" : "3d", cw, ccw,
                    b->textures[0] ? b->textures[0]->offset : 0);
        }
    }
    /* NFL_TRACE_DRAWS=<frame>[:<count>]: every draw of those frames, with its
     * surface and stage textures. */
    {
        static int on = -1;
        static unsigned from, count;
        if (on < 0) {
            const char *e = getenv("NFL_TRACE_DRAWS");
            on = e && *e;
            if (on) {
                from = (unsigned)atoi(e);
                count = strchr(e, ':') ? (unsigned)atoi(strchr(e, ':') + 1) : 1;
            }
        }
        if (on && s_frame >= from && s_frame < from + count) {
            int st;
            fprintf(stderr, "[DRAW] f%u surf %08X %ux%u verts %u",
                    s_frame, s->color_va, s->width, s->height, b->count);
            for (st = 0; st < 4; ++st)
                if (b->textures[st])
                    fprintf(stderr, " t%d=%08X %ux%u fmt %02X pitch %u", st,
                            b->textures[st]->offset, b->textures[st]->width,
                            b->textures[st]->height, b->textures[st]->color,
                            b->textures[st]->pitch);
            if (b->count)
                fprintf(stderr, " v0 (%.0f,%.0f) uv (%.3f,%.3f)",
                        b->vertices[0].x, b->vertices[0].y,
                        b->vertices[0].tex[0][0], b->vertices[0].tex[0][1]);
            if (b->count) {
                const Nv2aVertex *v = &b->vertices[0];
                fprintf(stderr, " d0 (%.2f %.2f %.2f %.2f) d1 (%.2f %.2f %.2f %.2f)",
                        v->d0[0], v->d0[1], v->d0[2], v->d0[3],
                        v->d1[0], v->d1[1], v->d1[2], v->d1[3]);
                for (st = 1; st < 4; ++st)
                    if (b->textures[st])
                        fprintf(stderr, " tc%d (%.2f %.2f %.2f %.2f)%s", st, v->tex[st][0],
                                v->tex[st][1], v->tex[st][2], v->tex[st][3],
                                b->textures[st]->cube ? " cube" : "");
                if (b->combiner)
                    fprintf(stderr, " rc %08llX", (unsigned long long)fnv(
                            (const uint32_t *)b->combiner, sizeof *b->combiner / 4));
            }
            for (st = 0; st < 4 && b->count; ++st)
                if (b->textures[st]) {
                    float lo[4] = {1e30f, 1e30f, 1e30f, 1e30f}, hi[4] = {-1e30f, -1e30f, -1e30f, -1e30f};
                    for (uint32_t i = 0; i < b->count; ++i)
                        for (int k = 0; k < 4; ++k) {
                            float v = b->vertices[i].tex[st][k];
                            if (v < lo[k]) lo[k] = v;
                            if (v > hi[k]) hi[k] = v;
                        }
                    fprintf(stderr, " | tc%d s %.3g..%.3g t %.3g..%.3g r %.3g..%.3g q %.3g..%.3g",
                            st, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], lo[3], hi[3]);
                }
            if (b->state) {
                const Nv2aRenderState *r = b->state;
                fprintf(stderr, " | blend %u %X %X %X at %u %X %u depth %u %X w%u mask %08X",
                        r->blend_enable, r->blend_src, r->blend_dst, r->blend_eq,
                        r->alpha_test_enable, r->alpha_func, r->alpha_ref,
                        r->depth_test_enable, r->depth_func, r->depth_write, r->color_mask);
            }
            for (st = 0; st < 4; ++st)
                if (b->textures[st])
                    fprintf(stderr, " | s%d lv %u flt %08X c0 %08X", st, b->textures[st]->levels,
                            b->textures[st]->filter, b->textures[st]->control0);
            fputc('\n', stderr);
        }
    }
    /* NFL_PICK=<frame>[-<last>/<step>]:<x>,<y>: the draws of that frame (or every
     * step-th frame from frame to last) with a triangle over
     * surface pixel (x, y): textures, and each covering triangle's corners
     * (position, 1/w, stage-0 uv). */
    {
        static int on = -1;
        static unsigned pf, pl, ps = 1, lastf = ~0u;
        static float px, py;
        static unsigned ndraw;
        if (on < 0) {
            const char *e = getenv("NFL_PICK");
            on = 0;
            if (e && sscanf(e, "%u-%u/%u:%f,%f", &pf, &pl, &ps, &px, &py) == 5)
                on = 1;
            else if (e && sscanf(e, "%u:%f,%f", &pf, &px, &py) == 3)
                on = 1, pl = pf, ps = 1;
            if (!ps) ps = 1;
            px += 0.5f; py += 0.5f;
        }
        /* NFL_DUMP_DRAW=<frame>:<t0 offset hex>: every vertex of that frame's
         * draws whose stage-0 texture is at that address. */
        {
            static int dd = -1; static unsigned df; static uint32_t dt;
            if (dd < 0) {
                const char *e = getenv("NFL_DUMP_DRAW");
                dd = e && sscanf(e, "%u:%x", &df, &dt) == 2;
            }
            if (dd && s_frame == df && b->textures[0] && b->textures[0]->offset == dt) {
                fprintf(stderr, "[DUMP] f%u verts %u t0=%08X\n", s_frame, b->count, dt);
                for (uint32_t i = 0; i < b->count; ++i) {
                    const Nv2aVertex *v = &b->vertices[i];
                    fprintf(stderr, "[DUMP]   %3u (%.1f, %.1f, z %.5g, rhw %.5g) uv (%.4f, %.4f)\n",
                            i, v->x, v->y, v->z, v->rhw, v->tex[0][0], v->tex[0][1]);
                }
            }
        }
        if (on && s_frame >= pf && s_frame <= pl && (s_frame - pf) % ps == 0) {
            unsigned shown = 0;
            if (lastf != s_frame) lastf = s_frame, ndraw = 0;
            ndraw++;
            for (uint32_t i = 0; i + 2 < b->count && shown < 3; i += 3) {
                const Nv2aVertex *v = &b->vertices[i];
                float d0 = (v[1].x - v[0].x) * (py - v[0].y) - (v[1].y - v[0].y) * (px - v[0].x);
                float d1 = (v[2].x - v[1].x) * (py - v[1].y) - (v[2].y - v[1].y) * (px - v[1].x);
                float d2 = (v[0].x - v[2].x) * (py - v[2].y) - (v[0].y - v[2].y) * (px - v[2].x);
                if (!((d0 >= 0 && d1 >= 0 && d2 >= 0) || (d0 <= 0 && d1 <= 0 && d2 <= 0)))
                    continue;
                if (!shown++) {
                    fprintf(stderr, "[PICK] f%u draw %u surf %08X verts %u", s_frame, ndraw,
                            s->color_va, b->count);
                    for (int st = 0; st < 4; ++st)
                        if (b->textures[st])
                            fprintf(stderr, " t%d=%08X %ux%u fmt %02X lv %u addr %u/%u flt %08X%s", st,
                                    b->textures[st]->offset, b->textures[st]->width,
                                    b->textures[st]->height, b->textures[st]->color,
                                    b->textures[st]->levels, b->textures[st]->addr_u,
                                    b->textures[st]->addr_v, b->textures[st]->filter,
                                    b->textures[st]->cube ? " cube" : "");
                    if (b->state)
                        fprintf(stderr, " blend %u depth %u/%X w%u cull %u face %X front %X ctl0 %08X"
                                " zrange %g..%g offset %u %g %g",
                                b->state->blend_enable, b->state->depth_test_enable,
                                b->state->depth_func, b->state->depth_write,
                                b->state->cull_enable, b->state->cull_face, b->state->front_face,
                                b->state->control0, b->state->depth_min, b->state->depth_max,
                                b->state->poly_offset_fill, b->state->poly_offset_factor,
                                b->state->poly_offset_bias);
                    fputc('\n', stderr);
                }
                for (int k = 0; k < 3; ++k)
                    fprintf(stderr, "[PICK]   tri %u v%d (%.1f, %.1f, z %.4g, rhw %.4g) uv (%.4f, %.4f) q %.4g\n",
                            i / 3, k, v[k].x, v[k].y, v[k].z, v[k].rhw, v[k].tex[0][0],
                            v[k].tex[0][1], v[k].tex[0][3]);
            }
        }
        /* NFL_PICK_DUMP=<max verts>: also every vertex of a picked draw that
         * small. */
        {
            static int pdmax = -1;
            if (pdmax < 0) {
                const char *e = getenv("NFL_PICK_DUMP");
                pdmax = e ? atoi(e) : 0;
            }
            if (on && pdmax && b->count <= (uint32_t)pdmax && lastf == s_frame) {
                int covered = 0;
                for (uint32_t i = 0; i + 2 < b->count && !covered; i += 3) {
                    const Nv2aVertex *v = &b->vertices[i];
                    float d0 = (v[1].x - v[0].x) * (py - v[0].y) - (v[1].y - v[0].y) * (px - v[0].x);
                    float d1 = (v[2].x - v[1].x) * (py - v[1].y) - (v[2].y - v[1].y) * (px - v[1].x);
                    float d2 = (v[0].x - v[2].x) * (py - v[2].y) - (v[0].y - v[2].y) * (px - v[2].x);
                    covered = (d0 >= 0 && d1 >= 0 && d2 >= 0) || (d0 <= 0 && d1 <= 0 && d2 <= 0);
                }
                for (uint32_t i = 0; covered && i < b->count; ++i) {
                    const Nv2aVertex *v = &b->vertices[i];
                    fprintf(stderr, "[PDUMP] f%u draw %u %3u (%.1f, %.1f, z %.5g, rhw %.5g) uv (%.4f, %.4f)\n",
                            s_frame, ndraw, i, v->x, v->y, v->z, v->rhw, v->tex[0][0], v->tex[0][1]);
                }
            }
        }
    }
    /* NFL_SKIP_TEX=<va>,...: leave out draws whose stage-0 texture is at one of
     * those addresses (finding which draw paints what). */
    {
        static int n = -1;
        static uint32_t skip[32];
        if (n < 0) {
            const char *e = getenv("NFL_SKIP_TEX");
            n = 0;
            while (e && *e && n < 32) {
                skip[n++] = (uint32_t)strtoul(e, (char **)&e, 16);
                while (*e == ',') ++e;
            }
        }
        if (n && b->textures[0]) {
            int i;
            for (i = 0; i < n; ++i)
                if (skip[i] == b->textures[0]->offset)
                    return;
        }
    }
    double t0 = qpc_now();
    be_draw_body(s, b);
    s_t_draw += qpc_now() - t0;
}

static void be_draw_body(const Nv2aSurface *s, const Nv2aBatch *b)
{
    const Nv2aRenderState *rs = b->state;
    Target *t;
    DrawConstants k = {0};
    D3D11_MAPPED_SUBRESOURCE m;
    uint32_t bytes = b->count * (uint32_t)sizeof(GpuVertex);
    UINT stride = sizeof(GpuVertex), offset;
    ID3D11ShaderResourceView *srv[13] = {NULL};   /* t0-3 2D, t4-7 cube, t9-12 volume */
    ID3D11SamplerState *smp[4] = {NULL, NULL, NULL, NULL};
    const Nv2aCombiner *rc = b->combiner;
    float bf[4];

    if (!b->count || bytes > VB_BYTES || (b->indices && (!b->index_count
                                                    || b->index_count * 4u > VB_BYTES)))
        return;
    t = bind_surface(s, rs);
    t->draws_this_frame++;

    k.inv_size[0] = 1.0f / (float)t->w;
    k.inv_size[1] = 1.0f / (float)t->h;
    k.zscale = rs->depth_max > 0 ? 1.0f / rs->depth_max : 1.0f / 16777215.0f;
    if (rs->alpha_test_enable) {
        k.alpha_func = (uint32_t)compare(rs->alpha_func);
        k.alpha_ref = rs->alpha_ref / 255.0f;
    }
    static int trace_rc = -1;
    if (trace_rc < 0) trace_rc = getenv("NFL_TRACE_RC") != NULL;
    if (rc && trace_rc) {
        static uint64_t seen[256]; static int nseen;
        uint64_t h = fnv((const uint32_t *)rc, sizeof *rc / 4);
        int i;
        for (i = 0; i < nseen && seen[i] != h; i++) {}
        if (i == nseen && nseen < 256) {
            const Nv2aVertex *v = &b->vertices[0];
            seen[nseen++] = h;
            fprintf(stderr, "[RC] n=%u ctl=%X prog=%X final %08X %08X fc %08X %08X\n",
                    rc->control & 0xFF, rc->control, rc->stage_program, rc->final0, rc->final1,
                    rc->final_c0, rc->final_c1);
            fprintf(stderr, "[RC]  dotmap %08X other_input %08X\n", rc->dot_mapping, rc->other_stage_input);
            for (uint32_t st = 0; st < (rc->control & 0xFF) && st < 8; st++)
                fprintf(stderr, "[RC]  %u: c %08X>%05X a %08X>%05X f %08X %08X\n", st,
                        rc->color_icw[st], rc->color_ocw[st], rc->alpha_icw[st],
                        rc->alpha_ocw[st], rc->factor0[st], rc->factor1[st]);
            for (int st = 0; st < 4; st++)
                if (b->textures[st])
                    fprintf(stderr, "[RC]  tex%d %08X %ux%u fmt %X pitch %u\n", st,
                            b->textures[st]->offset, b->textures[st]->width,
                            b->textures[st]->height, b->textures[st]->color,
                            b->textures[st]->pitch);
            fprintf(stderr, "[RC]  v0 d0 %.2f %.2f %.2f %.2f d1 %.2f %.2f %.2f %.2f t0 %.2f %.2f %.2f %.2f fog %.2f\n",
                    v->d0[0], v->d0[1], v->d0[2], v->d0[3], v->d1[0], v->d1[1], v->d1[2], v->d1[3],
                    v->tex[0][0], v->tex[0][1], v->tex[0][2], v->tex[0][3], v->fog);
        }
    }
    {
        static int dbg = -1;
        if (dbg < 0) dbg = getenv("NFL_RC_DEBUG") ? atoi(getenv("NFL_RC_DEBUG")) : 0;
        k.pad0 = (uint32_t)dbg;
    }
    if (rc) {
        k.rc_on = 1;
        k.control = rc->control;
        k.stage_program = rc->stage_program;
        k.dotstage = (rc->dot_mapping & 0xFFF)
                   | ((rc->other_stage_input & 3) << 12)
                   | (((rc->other_stage_input >> 16) & 3) << 14)
                   | (((rc->other_stage_input >> 20) & 3) << 16);
        k.final0 = rc->final0;
        k.final1 = rc->final1;
        memcpy(k.bump_mat, rc->bump_mat, sizeof k.bump_mat);
        memcpy(k.eye_vec, rc->eye_vec, sizeof rc->eye_vec);
        for (int st = 0; st < 4; st++) {
            k.bump_lum[st][0] = rc->bump_scale[st];
            k.bump_lum[st][1] = rc->bump_offset[st];
        }
        memcpy(k.color_icw, rc->color_icw, sizeof k.color_icw);
        memcpy(k.alpha_icw, rc->alpha_icw, sizeof k.alpha_icw);
        memcpy(k.color_ocw, rc->color_ocw, sizeof k.color_ocw);
        memcpy(k.alpha_ocw, rc->alpha_ocw, sizeof k.alpha_ocw);
        for (int i = 0; i < 8; i++) {
            rgba_from_argb(rc->factor0[i], k.factor0[i]);
            rgba_from_argb(rc->factor1[i], k.factor1[i]);
        }
        rgba_from_argb(rc->final_c0, k.final_c0);
        rgba_from_argb(rc->final_c1, k.final_c1);
        memcpy(k.fog_color, b->fog_color, sizeof b->fog_color);
    } else {
        k.stage_program = 1;            /* stage 0: 2D, the rest off */
    }
    for (int st = 0; st < 4; st++) {
        const Nv2aTexture *tx = rc ? b->textures[st] : (st ? NULL : b->texture);
        ID3D11ShaderResourceView *v;
        if (!tx || !(v = texture_view(tx)))
            continue;
        if (tx->volume) {
            srv[9 + st] = v;            /* a Texture3D view */
            k.tex_scale[st][3] = 2.0f;
        } else if (tx->cube && tx->width == tx->height) {
            srv[4 + st] = v;            /* a TextureCube view */
            k.tex_scale[st][3] = 1.0f;
        } else {
            srv[st] = v;
        }
        k.tex_scale[st][0] = tx->normalized ? 1.0f : 1.0f / (float)tx->width;
        k.tex_scale[st][1] = tx->normalized ? 1.0f : 1.0f / (float)tx->height;
        k.tex_scale[st][2] = 1.0f;
        smp[st] = sampler_state(tx->addr_u, tx->addr_v, tx->volume ? tx->addr_p : 0,
                                tx->filter, tx->control0);
    }
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 13, srv);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 4, smp);
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_cb, 0, NULL, &k, 0, 0);

    if (s_vb_pos + bytes > VB_BYTES) {
        ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        s_vb_pos = 0;
    } else {
        ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_vb, 0,
                                s_vb_pos ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD,
                                0, &m);
    }
    {
        GpuVertex *out = (GpuVertex *)((uint8_t *)m.pData + s_vb_pos);
        for (uint32_t i = 0; i < b->count; i++) {
            const Nv2aVertex *v = &b->vertices[i];
            GpuVertex *g = &out[i];
            g->p[0] = v->x; g->p[1] = v->y; g->p[2] = v->z; g->p[3] = v->rhw;
            memcpy(g->d0, v->d0, sizeof g->d0);
            memcpy(g->d1, v->d1, sizeof g->d1);
            memcpy(g->t, v->tex, sizeof g->t);
            g->fog = v->fog;
        }
    }
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_vb, 0);
    offset = s_vb_pos;
    s_vb_pos += bytes;

    bf[0] = ((rs->blend_color >> 16) & 0xFF) / 255.0f;
    bf[1] = ((rs->blend_color >> 8) & 0xFF) / 255.0f;
    bf[2] = (rs->blend_color & 0xFF) / 255.0f;
    bf[3] = (rs->blend_color >> 24) / 255.0f;
    ID3D11DeviceContext_OMSetBlendState(s_ctx, blend_state(rs), bf, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, depth_state(rs), rs->stencil_ref);
    ID3D11DeviceContext_RSSetState(s_ctx, raster_state(rs));
    /* SET_WINDOW_CLIP_*: the hardware draws only inside the rectangle. NFL
     * 2K5 confines its 3D scene to 40..679 x 16..463 and resets depth there
     * with a quad after the backdrop; drawn past it, the backdrop (ground and
     * parking lots, own projection) won the depth test in the top 16 rows,
     * a smeared band above the stands. NFL_NO_WINDOW_CLIP=1: draw everywhere. */
    if (s_window_clip && rs->window_clip) {
        D3D11_RECT r = { (LONG)(rs->window_x0 * s_scale), (LONG)(rs->window_y0 * s_scale),
                         (LONG)(rs->window_x1 * s_scale), (LONG)(rs->window_y1 * s_scale) };
        ID3D11DeviceContext_RSSetScissorRects(s_ctx, 1, &r);
    }
    ID3D11DeviceContext_IASetVertexBuffers(s_ctx, 0, 1, &s_vb, &stride, &offset);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, s_layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 0, 1, &s_cb);
    {
        int zw = k.rc_on && (((k.stage_program >> 10) & 31) == 10
                             || ((k.stage_program >> 15) & 31) == 10);
        ID3D11DeviceContext_PSSetShader(s_ctx, ps_for(&k, zw, zw ? s_ps_zw : s_ps), NULL, 0);
    }
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 0, 1, &s_cb);
    gt_before();
    if (b->indices) {
        uint32_t ibytes = b->index_count * 4u;
        D3D11_MAPPED_SUBRESOURCE mi;
        if (s_ib_pos + ibytes > VB_BYTES) {
            ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_ib, 0, D3D11_MAP_WRITE_DISCARD, 0, &mi);
            s_ib_pos = 0;
        } else {
            ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_ib, 0,
                                    s_ib_pos ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD,
                                    0, &mi);
        }
        memcpy((uint8_t *)mi.pData + s_ib_pos, b->indices, ibytes);
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_ib, 0);
        ID3D11DeviceContext_IASetIndexBuffer(s_ctx, s_ib, DXGI_FORMAT_R32_UINT, s_ib_pos);
        s_ib_pos += ibytes;
        ID3D11DeviceContext_DrawIndexed(s_ctx, b->index_count, 0, 0);
    } else {
        ID3D11DeviceContext_Draw(s_ctx, b->count, 0);
    }
    if (s_ps_mode == 3) pc_draw(t, rs, b);
    if (s_gt_on > 0) {
        GtDraw d;
        memset(&d, 0, sizeof d);
        d.kind = 'D';
        d.prog = k.stage_program; d.ctl = k.control; d.surf = s->color_va;
        d.verts = b->indices ? b->index_count : b->count;
        d.blend = rs->blend_enable ? rs->blend_src << 16 | (rs->blend_dst & 0xFFFF) : 0;
        if (b->textures[0]) {
            d.tex = b->textures[0]->offset; d.tw = b->textures[0]->width; d.th = b->textures[0]->height;
        }
        d.key = (rc ? fnv((const uint32_t *)rc, offsetof(Nv2aCombiner, factor0) / 4) : 0) * 31 + d.surf + d.blend;
        gt_after(&d);
    }
    t->dirty = 1;          /* (a texture view may have resolved it since bind_surface) */
    {
        ID3D11ShaderResourceView *none[8] = {NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL};
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 8, none);
    }
}

static void be_flip(void)
{
    /* D3DDevice_Swap presents (gfx_present); the executor's flip has
     * nothing left to do. */
}

static const Nv2aBackend s_backend = { be_clear, be_draw, be_flip, NV2A_BACKEND_INDEXED };

/* ── Public ────────────────────────────────────────────────────────────── */

void *gfx_window(void) { return s_window; }

void gfx_set_gamma(const uint8_t ramp[3 * 256])
{
    /* Applied at the next present (the ramp is read at scan-out). */
    if (memcmp(s_gamma, ramp, sizeof s_gamma) == 0)
        return;                                 /* the game sets it every frame */
    memcpy(s_gamma, ramp, sizeof s_gamma);
    InterlockedExchange(&s_gamma_dirty, 1);
}

static void gamma_upload(void)
{
    uint32_t texels[256];
    if (!InterlockedExchange(&s_gamma_dirty, 0))
        return;
    for (int i = 0; i < 256; i++)
        texels[i] = s_gamma[i] | (uint32_t)s_gamma[256 + i] << 8
                  | (uint32_t)s_gamma[512 + i] << 16 | 0xFF000000u;
    if (!s_gamma_tex) {
        D3D11_TEXTURE2D_DESC d = {0};
        D3D11_SUBRESOURCE_DATA init = {texels, sizeof texels, 0};
        d.Width = 256; d.Height = 1; d.MipLevels = 1; d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, &init, &s_gamma_tex)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_gamma_tex,
                                                         NULL, &s_gamma_srv)))
            fatal("gamma ramp texture", E_FAIL);
    } else {
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_gamma_tex, 0, NULL,
                                              texels, sizeof texels, 0);
    }
}

/* The window, the device and the swap chain: before the launcher (which draws
 * with them) or at gfx_init. NFL_WINDOW=<w>x<h> (default 1280x960),
 * NFL_FULLSCREEN=1 (the display's own size, borderless). */
static void swap_resize(uint32_t w, uint32_t h)
{
    ID3D11Texture2D *back;
    HRESULT hr;
    if (!s_swap || !w || !h || (w == s_sc_w && h == s_sc_h))
        return;
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    if (s_back_rtv) ID3D11RenderTargetView_Release(s_back_rtv);
    s_back_rtv = NULL;
    hr = IDXGISwapChain1_ResizeBuffers(s_swap, 0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) fatal("ResizeBuffers", hr);
    IDXGISwapChain1_GetBuffer(s_swap, 0, &IID_ID3D11Texture2D, (void **)&back);
    ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)back, NULL, &s_back_rtv);
    ID3D11Texture2D_Release(back);
    s_sc_w = w;
    s_sc_h = h;
}

void gfx_open(void)
{
    HWND hwnd;
    HRESULT hr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0, got;
    UINT flags = 0;
    const char *e;
    int ww = 1280, wh = 960, pw = 0, ph = 0;

    if (s_dev)
        return;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) {
        fprintf(stderr, "[GFX] SDL_Init: %s\n", SDL_GetError());
        ExitProcess(1);
    }
    e = getenv("NFL_WINDOW");
    if (e && sscanf(e, "%dx%d", &ww, &wh) == 2 && (ww < 320 || wh < 240))
        ww = 1280, wh = 960;
    s_window = SDL_CreateWindow("ESPN NFL 2K5", ww, wh, SDL_WINDOW_RESIZABLE);
    if (!s_window) {
        fprintf(stderr, "[GFX] SDL_CreateWindow: %s\n", SDL_GetError());
        ExitProcess(1);
    }
    e = getenv("NFL_FULLSCREEN");
    if (e && *e && *e != '0') {
        SDL_SetWindowFullscreen(s_window, true);
        SDL_SyncWindow(s_window);
    }
    hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(s_window),
                                        SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);

    e = getenv("NFL_D3D_DEBUG");
    if (e && *e && *e != '0')
        flags |= D3D11_CREATE_DEVICE_DEBUG;
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, &fl, 1,
                           D3D11_SDK_VERSION, &s_dev, &got, &s_ctx);
    if (FAILED(hr)) fatal("D3D11CreateDevice", hr);

    SDL_GetWindowSizeInPixels(s_window, &pw, &ph);
    if (pw < 1 || ph < 1) pw = ww, ph = wh;
    {
        IDXGIDevice *dxgi_dev;
        IDXGIAdapter *adapter;
        IDXGIFactory2 *factory;
        DXGI_SWAP_CHAIN_DESC1 sd = {0};
        ID3D11Texture2D *back;
        ID3D11Device_QueryInterface(s_dev, &IID_IDXGIDevice, (void **)&dxgi_dev);
        IDXGIDevice_GetAdapter(dxgi_dev, &adapter);
        IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);
        sd.Width = (UINT)pw; sd.Height = (UINT)ph;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.Scaling = DXGI_SCALING_STRETCH;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)s_dev, hwnd, &sd,
                                                  NULL, NULL, &s_swap);
        if (FAILED(hr)) fatal("CreateSwapChainForHwnd", hr);
        /* Alt+Enter is SDL's to handle (the launcher's full-screen option). */
        IDXGIFactory2_MakeWindowAssociation(factory, hwnd, DXGI_MWA_NO_ALT_ENTER);
        IDXGISwapChain1_GetBuffer(s_swap, 0, &IID_ID3D11Texture2D, (void **)&back);
        ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)back, NULL, &s_back_rtv);
        ID3D11Texture2D_Release(back);
        IDXGIFactory2_Release(factory);
        IDXGIAdapter_Release(adapter);
        IDXGIDevice_Release(dxgi_dev);
    }
    s_sc_w = (uint32_t)pw;
    s_sc_h = (uint32_t)ph;
}

void *gfx_d3d_device(void) { return s_dev; }
void *gfx_d3d_context(void) { return s_ctx; }
void gfx_window_resized(void)
{
    int w = 0, h = 0;
    if (s_window && SDL_GetWindowSizeInPixels(s_window, &w, &h))
        swap_resize((uint32_t)w, (uint32_t)h);
}

void gfx_apply_window(int width, int height, int fullscreen)
{
    if (!s_window)
        return;
    if (fullscreen) {
        SDL_SetWindowFullscreen(s_window, true);
    } else {
        SDL_SetWindowFullscreen(s_window, false);
        SDL_SetWindowSize(s_window, width, height);
        SDL_SetWindowPosition(s_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    SDL_SyncWindow(s_window);
    gfx_window_resized();
}

void gfx_ui_frame_begin(void)
{
    float c[4] = {0, 0, 0, 1};
    D3D11_VIEWPORT vp = {0, 0, (float)s_sc_w, (float)s_sc_h, 0, 1};
    gfx_window_resized();
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_back_rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s_back_rtv, c);
}

void gfx_ui_frame_end(void) { IDXGISwapChain1_Present(s_swap, 1, 0); }

/* The swap chain's back buffer (before Present) as a 32-bit BMP. */
/* A shot of the next frame shown (gfx_shot_next_frame). */
static char s_shot_next[512];

void gfx_shot_next_frame(const char *path)
{
    snprintf(s_shot_next, sizeof s_shot_next, "%s", path);
}

int gfx_save_backbuffer_bmp(const char *path)
{
    ID3D11Texture2D *back = NULL, *staging = NULL;
    D3D11_TEXTURE2D_DESC d;
    D3D11_MAPPED_SUBRESOURCE m;
    FILE *f;
    int ok = 0;
    if (!s_swap || FAILED(IDXGISwapChain1_GetBuffer(s_swap, 0, &IID_ID3D11Texture2D, (void **)&back)))
        return 0;
    ID3D11Texture2D_GetDesc(back, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &staging))) {
        ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)staging, (ID3D11Resource *)back);
        if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m))) {
            if ((f = fopen(path, "wb")) != NULL) {
                uint32_t row = d.Width * 4, y;
                uint8_t h[54] = {'B', 'M'};
                *(uint32_t *)(h + 2) = 54 + row * d.Height;
                *(uint32_t *)(h + 10) = 54;
                *(uint32_t *)(h + 14) = 40;
                *(int32_t *)(h + 18) = (int32_t)d.Width;
                *(int32_t *)(h + 22) = (int32_t)d.Height;
                *(uint16_t *)(h + 26) = 1;
                *(uint16_t *)(h + 28) = 32;
                *(uint32_t *)(h + 34) = row * d.Height;
                fwrite(h, 1, 54, f);
                for (y = d.Height; y-- > 0;)
                    fwrite((const uint8_t *)m.pData + (size_t)y * m.RowPitch, 1, row, f);
                fclose(f);
                ok = 1;
            }
            ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)staging, 0);
        }
        ID3D11Texture2D_Release(staging);
    }
    ID3D11Texture2D_Release(back);
    return ok;
}

void gfx_init(uint32_t width, uint32_t height)
{
    HWND hwnd;
    HRESULT hr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0, got;
    UINT flags = 0;
    const char *e;

    if (s_ready)
        return;
    s_ready = 1;
    s_disp_w = width;
    s_disp_h = height;
    e = getenv("NFL_CULL");
    s_cull = e && *e && *e != '0';
    e = getenv("NFL_NO_WINDOW_CLIP");
    s_window_clip = !(e && *e && *e != '0');
    gfx_open();
    e = getenv("NFL_ASPECT");
    if (e && !strcmp(e, "16:9")) s_aspect = 16.0f / 9.0f;
    else if (e && !strcmp(e, "stretch")) s_aspect = 0.0f;
    e = getenv("NFL_ANISO");
    s_aniso = e ? (UINT)atoi(e) : 0;
    if (s_aniso > 16) s_aniso = 16;
    e = getenv("NFL_MSAA");
    s_msaa = e ? (UINT)atoi(e) : 1;
    while (s_msaa > 1) {                  /* the most this GPU does, up to the asked */
        UINT q1 = 0, q2 = 0;
        ID3D11Device_CheckMultisampleQualityLevels(s_dev, DXGI_FORMAT_B8G8R8A8_UNORM, s_msaa, &q1);
        ID3D11Device_CheckMultisampleQualityLevels(s_dev, DXGI_FORMAT_D24_UNORM_S8_UINT, s_msaa, &q2);
        if (q1 && q2) break;
        s_msaa >>= 1;
    }
    if (s_msaa < 1) s_msaa = 1;
    e = getenv("NFL_RENDER_SCALE");
    s_scale_auto = e && !strcmp(e, "auto");
    if (s_scale_auto)
        s_scale = auto_scale();
    else if (e)
        s_scale = (uint32_t)atoi(e);
    if (s_scale < 1) s_scale = 1;
    if (s_scale > 8) s_scale = 8;
    fprintf(stderr, "[GFX] options: %ux resolution (%ux%u), antialiasing %ux, anisotropic %ux, aspect %s\n",
            s_scale, width * s_scale, height * s_scale, s_msaa,
            s_aniso > 1 ? s_aniso : 1, s_aspect == 0 ? "stretch" : s_aspect > 1.5f ? "16:9" : "4:3");
    (void)hwnd; (void)hr; (void)fl; (void)got; (void)flags;

    {
        ID3DBlob *vs = compile("vs_main", "vs_5_0"), *ps = compile("ps_main", "ps_5_0");
        ID3DBlob *pszw = compile("ps_main_zw", "ps_5_0");
        ID3DBlob *bvs = compile("blit_vs", "vs_5_0"), *bps = compile("blit_ps", "ps_5_0");
        ID3DBlob *cps = compile("copy_ps", "ps_5_0");
        ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(cps),
                                       ID3D10Blob_GetBufferSize(cps), NULL, &s_copy_ps);
        ID3D10Blob_Release(cps);
        D3D11_INPUT_ELEMENT_DESC il[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0,   D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR",    1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 64,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 80,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 96,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"FOG",      0, DXGI_FORMAT_R32_FLOAT,          0, 112, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(vs),
                                        ID3D10Blob_GetBufferSize(vs), NULL, &s_vs);
        ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(ps),
                                       ID3D10Blob_GetBufferSize(ps), NULL, &s_ps);
        ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(pszw),
                                       ID3D10Blob_GetBufferSize(pszw), NULL, &s_ps_zw);
        ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(bvs),
                                        ID3D10Blob_GetBufferSize(bvs), NULL, &s_blit_vs);
        ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(bps),
                                       ID3D10Blob_GetBufferSize(bps), NULL, &s_blit_ps);
        hr = ID3D11Device_CreateInputLayout(s_dev, il, (UINT)(sizeof il / sizeof il[0]), ID3D10Blob_GetBufferPointer(vs),
                                            ID3D10Blob_GetBufferSize(vs), &s_layout);
        if (FAILED(hr)) fatal("CreateInputLayout", hr);
        ID3D10Blob_Release(vs); ID3D10Blob_Release(ps);
        ID3D10Blob_Release(bvs); ID3D10Blob_Release(bps);
    }
    {
        D3D11_BUFFER_DESC d = {0};
        d.ByteWidth = VB_BYTES;
        d.Usage = D3D11_USAGE_DYNAMIC;
        d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        hr = ID3D11Device_CreateBuffer(s_dev, &d, NULL, &s_vb);
        if (SUCCEEDED(hr)) {
            D3D11_BUFFER_DESC di = d;
            di.BindFlags = D3D11_BIND_INDEX_BUFFER;
            hr = ID3D11Device_CreateBuffer(s_dev, &di, NULL, &s_ib);
        }
        if (FAILED(hr)) fatal("vertex buffer", hr);
        d.ByteWidth = (sizeof(DrawConstants) + 15) & ~15u;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        d.CPUAccessFlags = 0;
        hr = ID3D11Device_CreateBuffer(s_dev, &d, NULL, &s_cb);
        if (FAILED(hr)) fatal("constant buffer", hr);
    }
    {
        D3D11_SAMPLER_DESC d = {0};
        d.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        d.AddressU = d.AddressV = d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        d.MaxLOD = D3D11_FLOAT32_MAX;
        ID3D11Device_CreateSamplerState(s_dev, &d, &s_blit_sampler);
    }
    for (int i = 0; i < 256; i++)
        s_gamma[i] = s_gamma[256 + i] = s_gamma[512 + i] = (uint8_t)i;

    ps_spec_init();
    nv2a_backend_register(&s_backend);
    fprintf(stderr, "[GFX] Direct3D 11 ready: %ux%u display surface\n", width, height);
}

void gfx_resize(uint32_t width, uint32_t height)
{
    if (!s_dev || (width == s_disp_w && height == s_disp_h))
        return;
    s_disp_w = width;
    s_disp_h = height;
    fprintf(stderr, "[GFX] display surface now %ux%u\n", width, height);
}

/* The colour surface Swap shows (the buffers rotate, d3d_hle.c);
 * before it has drawn there, show the surface drawn most this frame. */
void gfx_set_display_surface(uint32_t color_va) { s_display_va = color_va; }

/* The buffers the display surface rotates through (they share one depth). */
void gfx_set_display_buffers(const uint32_t *va, uint32_t n)
{
    s_ndisplay_bufs = n > 3 ? 3 : n;
    for (uint32_t i = 0; i < s_ndisplay_bufs; i++)
        s_display_bufs[i] = va[i];
}

void gfx_clear(uint32_t flags, uint32_t argb, float z, uint32_t stencil)
{
    Nv2aSurface s = {0};
    Target *t;
    if (!s_dev)
        return;
    s.color_va = s_display_va;
    s.width = s_disp_w;
    s.height = s_disp_h;
    t = target_for(s.color_va, 0, s.width, s.height);
    t->dirty = 1;
    if (flags & 0xF0) {
        float c[4] = { ((argb >> 16) & 0xFF) / 255.0f, ((argb >> 8) & 0xFF) / 255.0f,
                       (argb & 0xFF) / 255.0f, (argb >> 24) / 255.0f };
        ID3D11DeviceContext_ClearRenderTargetView(s_ctx, t->rtv, c);
    }
    if (flags & 3)
        ID3D11DeviceContext_ClearDepthStencilView(s_ctx, t->dsv,
            ((flags & 1) ? D3D11_CLEAR_DEPTH : 0) | ((flags & 2) ? D3D11_CLEAR_STENCIL : 0),
            z, (UINT8)stencil);
}

/* AUTO resolution: the smallest multiple of 480 lines at least as tall as the
 * picture is shown in the window (as present places it), 1..8. */
static uint32_t auto_scale(void)
{
    float ph = (float)(s_sc_h - ticker_height((int)s_sc_h));
    uint32_t n;
    if (s_aspect > 0 && s_sc_h && (float)s_sc_w / ph < s_aspect)
        ph = (float)s_sc_w / s_aspect;
    n = (uint32_t)((ph + 479.0f) / 480.0f);
    return n < 1 ? 1 : n > 8 ? 8 : n;
}

/* Every render target remade at the current s_scale: the picture (colour and
 * alpha) drawn across at the new size, so a surface the game drew earlier and
 * reads later (render to texture) keeps its contents; depth / stencil cleared
 * (the game clears them each frame). */
static void targets_rescale(void)
{
    for (int i = 0; i < s_ntargets; i++) {
        Target *t = &s_targets[i];
        Target old = *t;
        D3D11_VIEWPORT vp;
        if (!old.tex)
            continue;
        target_resolve(&old);
        target_make(t);
        vp.TopLeftX = vp.TopLeftY = 0;
        vp.Width = (float)t->sw; vp.Height = (float)t->sh;
        vp.MinDepth = 0; vp.MaxDepth = 1;
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &t->rtv, NULL);
        ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
        ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
        ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
        ID3D11DeviceContext_RSSetState(s_ctx, NULL);
        ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
        ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(s_ctx, s_copy_ps, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &old.srv);
        ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_sampler);
        ID3D11DeviceContext_Draw(s_ctx, 3, 0);
        {
            ID3D11ShaderResourceView *none = NULL;
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
        }
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
        if (t->ms)
            t->dirty = 1;
        if (old.rtv) ID3D11RenderTargetView_Release(old.rtv);
        if (old.srv) ID3D11ShaderResourceView_Release(old.srv);
        if (old.tex) ID3D11Texture2D_Release(old.tex);
        if (old.dsv) ID3D11DepthStencilView_Release(old.dsv);
        if (old.depth) ID3D11Texture2D_Release(old.depth);
        if (old.ms) ID3D11Texture2D_Release(old.ms);
    }
    /* every draw sets its whole state again (as after present) */
}

/* After each frame: with AUTO, a window whose size calls for another multiple
 * (held for 20 frames, so dragging an edge doesn't remake the targets every
 * frame) gets it. NFL_TRACE_SCALE=1 logs the changes. */
static void rescale_check(void)
{
    static uint32_t want, since;
    uint32_t n;
    if (!s_scale_auto)
        return;
    n = auto_scale();
    if (n == s_scale) {
        want = 0;
        return;
    }
    if (n != want) {
        want = n;
        since = s_frame;
        return;
    }
    if (s_frame - since < 20)
        return;
    fprintf(stderr, "[GFX] window %ux%u: resolution %ux -> %ux (%ux%u)\n", s_sc_w, s_sc_h,
            s_scale, n, s_disp_w * n, s_disp_h * n);
    s_scale = n;
    want = 0;
    targets_rescale();
}

static void pump_events(void)
{
    SDL_Event ev;
    netplay_frame();
    /* (WinMain's thread pumps the window's messages into this queue) */
    while (SDL_PeepEvents(&ev, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) > 0) {
        if (ev.type == SDL_EVENT_QUIT || ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            fprintf(stderr, "[GFX] window closed\n");
            fflush(stderr);
            netplay_quit();
            ExitProcess(0);
        }
        if (ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
            swap_resize((uint32_t)ev.window.data1, (uint32_t)ev.window.data2);
            continue;
        }
        /* Escape leaves the game for the launcher (main.c); the game never sees it. */
        if ((ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_KEY_UP)
            && ev.key.key == SDLK_ESCAPE) {
            if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat)
                nfl_escape_to_launcher();
            continue;
        }
        nfl_input_pump_event(&ev);
    }
}

/* Write a target's pixels to a 32-bit BMP (bottom-up rows, BGRA as stored). */
static void save_target_bmp(const Target *t, const char *path)
{
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D *staging = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    FILE *f;
    uint32_t y;

    target_resolve((Target *)t);
    ID3D11Texture2D_GetDesc(t->tex, &d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &staging)))
        return;
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)staging,
                                     (ID3D11Resource *)t->tex);
    if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)staging, 0,
                                          D3D11_MAP_READ, 0, &m))) {
        f = fopen(path, "wb");
        if (f) {
            uint32_t row = d.Width * 4, size = 54 + row * d.Height;
            uint8_t h[54] = {'B', 'M'};
            *(uint32_t *)(h + 2) = size;
            *(uint32_t *)(h + 10) = 54;
            *(uint32_t *)(h + 14) = 40;
            *(int32_t *)(h + 18) = (int32_t)d.Width;
            *(int32_t *)(h + 22) = (int32_t)d.Height;
            *(uint16_t *)(h + 26) = 1;
            *(uint16_t *)(h + 28) = 32;
            *(uint32_t *)(h + 34) = row * d.Height;
            fwrite(h, 1, 54, f);
            for (y = d.Height; y-- > 0;) {
                const uint8_t *src = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
                /* opaque: the game's alpha is not meant for the viewer.
                 * The gamma ramp is applied as at scan-out (BGRA bytes),
                 * unless NFL_SHOT_RAW asks for the target as drawn. */
                int raw = getenv("NFL_SHOT_RAW") != NULL;
                for (uint32_t x = 0; x < d.Width; x++) {
                    uint8_t px[4] = {src[4 * x], src[4 * x + 1], src[4 * x + 2], 0xFF};
                    if (!raw) {
                        px[0] = s_gamma[512 + px[0]];
                        px[1] = s_gamma[256 + px[1]];
                        px[2] = s_gamma[px[2]];
                    }
                    fwrite(px, 1, 4, f);
                }
            }
            fclose(f);
            fprintf(stderr, "[GFX] frame %u saved to %s (target %08X, %ux%u)\n",
                    s_frame, path, t->color_va, d.Width, d.Height);
        }
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)staging, 0);
    }
    ID3D11Texture2D_Release(staging);
}

/* NFL_BUMP_SELFTEST=1: the bump-env stage modes drawn through this back end
 * and read back, the same cases as the toolkit's tests/nv2a_bump_env (whose
 * software path they must match): stage 1 bump-envs from stage 0's
 * (blue, green) as signed bytes into a texture holding each texel's position
 * (red x * 16, green y * 16), nearest, clamped; mode 7 scales by red; stage 2
 * reads stage 1 when OTHER_STAGE_INPUT says so. The game never draws these
 * modes, so this is how the shader is checked. Prints and exits. */
extern uint32_t xbox_ContiguousAlloc(uint32_t size, uint32_t alignment);
extern ptrdiff_t xbox_GetMemoryOffset(void);
extern void nv2a_pb_exec_span(int begin);

static int bump_selftest_case(const char *what, uint32_t surf_va, uint32_t bump_va,
                              uint32_t posn_va, uint32_t prog, uint32_t other, int st,
                              const float M[4], float scale, float offset,
                              int dx, int dy, float lumk)
{
    enum { N = 16 };
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    Nv2aSurface sf = {0};
    Nv2aRenderState rs = {0};
    Nv2aCombiner rc = {0};
    Nv2aTexture tx[3] = {{0}};
    Nv2aBatch b = {0};
    Nv2aVertex v[6] = {{0}};
    const float c[6][2] = { {0, 0}, {N, 0}, {N, N}, {0, 0}, {N, N}, {0, N} };
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D *staging = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    Target *t;
    int bad = 0, x, y;
    uint32_t got88 = 0;

    sf.color_va = surf_va; sf.width = N; sf.height = N; sf.pitch = N * 4;
    sf.bytes_per_pixel = 4; sf.aa_sx = sf.aa_sy = 1;
    rs.color_mask = 0x01010101u; rs.depth_max = 16777215.0f;
    rs.depth_func = 0x207; rs.stencil_func = 0x207;
    rs.stencil_fail = rs.stencil_zfail = rs.stencil_zpass = 0x1E00;
    rc.stage_program = prog;
    rc.other_stage_input = other;
    rc.final0 = st == 1 ? 9u : 10u;               /* D = T1 / T2 */
    rc.final1 = 0x20u << 8;                       /* final alpha 1 */
    memcpy(rc.bump_mat[st], M, sizeof(float) * 4);
    rc.bump_scale[st] = scale;
    rc.bump_offset[st] = offset;
    for (int k = 0; k < 3; k++) {
        tx[k].width = tx[k].height = N; tx[k].pitch = N * 4; tx[k].color = 0x12;
        tx[k].addr_u = tx[k].addr_v = 3; tx[k].levels = 1;
        tx[k].filter = (1u << 24) | (1u << 16);   /* nearest */
    }
    tx[0].offset = bump_va;
    tx[1].offset = st == 1 ? posn_va : bump_va;
    tx[2].offset = posn_va;
    for (int i = 0; i < 6; i++) {
        v[i].x = c[i][0]; v[i].y = c[i][1]; v[i].rhw = 1;
        for (int k = 0; k < 4; k++) { v[i].d0[k] = 1; v[i].tex[k][0] = c[i][0];
                                      v[i].tex[k][1] = c[i][1]; v[i].tex[k][3] = 1; }
        v[i].fog = 1;
    }
    b.vertices = v; b.count = 6; b.state = &rs; b.combiner = &rc;
    b.textures[0] = &tx[0]; b.textures[1] = &tx[1];
    if (st == 2) b.textures[2] = &tx[2];
    (void)mem;
    be_clear(&sf, &rs, 0xF0, 0xFF808080u, 0);
    be_draw(&sf, &b);

    t = target_for(surf_va, 0, N, N);
    target_resolve(t);
    ID3D11Texture2D_GetDesc(t->tex, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &staging)))
        return 1;
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)staging, (ID3D11Resource *)t->tex);
    if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m))) {
        ID3D11Texture2D_Release(staging);
        return 1;
    }
    for (y = 3; y < N - 3; y++)
        for (x = 3; x < N - 3; x++) {
            uint32_t p = ((const uint32_t *)((const uint8_t *)m.pData
                          + (size_t)(y * s_scale + s_scale / 2) * m.RowPitch))[x * s_scale + s_scale / 2];
            int r = (int)((p >> 16) & 0xFF), g = (int)((p >> 8) & 0xFF), bl = (int)(p & 0xFF);
            int wr = (int)((x + dx) * 16 * lumk + 0.5f), wg = (int)((y + dy) * 16 * lumk + 0.5f);
            int wb = (int)(0x55 * lumk + 0.5f);
            if (wr > 255) wr = 255;                   /* the output clamps */
            if (wg > 255) wg = 255;
            if (x == 8 && y == 8) got88 = p;
            if (abs(r - wr) > 1 || abs(g - wg) > 1 || abs(bl - wb) > 1) {
                if (bad++ < 3)
                    fprintf(stderr, "[BUMPTEST]   %s (%d,%d): %d %d %d, want %d %d %d\n", what,
                            x, y, r, g, bl, wr, wg, wb);
            }
        }
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)staging, 0);
    ID3D11Texture2D_Release(staging);
    fprintf(stderr, "[BUMPTEST] %s: (8,8) = %08X, %s\n", what, got88, bad ? "FAIL" : "ok");
    return bad != 0;
}

/* The dot-product and dependent modes, the cases of the toolkit's
 * tests/nv2a_dot_modes: stage 0 reads a constant "normal" texel, stages 1-3
 * the position texture; stage st's coordinate component j is
 * k[st][j][0] x + k[st][j][1] y + k[st][j][2]. */
static int read_target16(uint32_t surf_va, uint32_t out[16 * 16])
{
    Target *t = target_for(surf_va, 0, 16, 16);
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D *staging = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    target_resolve(t);
    ID3D11Texture2D_GetDesc(t->tex, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &staging)))
        return 0;
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)staging, (ID3D11Resource *)t->tex);
    if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m))) {
        ID3D11Texture2D_Release(staging);
        return 0;
    }
    /* one texel per game pixel: the middle of its s_scale x s_scale block */
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++)
            memcpy(out + 16 * y + x, (const uint8_t *)m.pData
                   + (size_t)(y * s_scale + s_scale / 2) * m.RowPitch
                   + (size_t)(x * s_scale + s_scale / 2) * 4, 4);
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)staging, 0);
    ID3D11Texture2D_Release(staging);
    return 1;
}

typedef struct { float k[4][4][3]; } DotCoords;

static void dot_draw(uint32_t surf, uint32_t zeta, uint32_t norm_va, uint32_t posn_va,
                     uint32_t prog, uint32_t d, uint32_t maps, const DotCoords *dc,
                     const float eye[3], float z)
{
    enum { N = 16 };
    Nv2aSurface sf = {0};
    Nv2aRenderState rs = {0};
    Nv2aCombiner rc = {0};
    Nv2aTexture tx[4] = {{0}};
    Nv2aBatch b = {0};
    Nv2aVertex v[6] = {{0}};
    const float c[6][2] = { {0, 0}, {N, 0}, {N, N}, {0, 0}, {N, N}, {0, N} };
    sf.color_va = surf; sf.width = N; sf.height = N; sf.pitch = N * 4;
    sf.bytes_per_pixel = 4; sf.aa_sx = sf.aa_sy = 1;
    rs.color_mask = 0x01010101u; rs.depth_max = 16777215.0f;
    rs.stencil_func = 0x207;
    rs.stencil_fail = rs.stencil_zfail = rs.stencil_zpass = 0x1E00;
    rs.zeta_va = zeta;
    rs.depth_test_enable = zeta != 0; rs.depth_func = zeta ? 0x201 : 0x207; rs.depth_write = zeta != 0;
    rc.stage_program = prog; rc.dot_mapping = maps;
    rc.final0 = d; rc.final1 = 0x20u << 8;
    if (eye) memcpy(rc.eye_vec, eye, sizeof rc.eye_vec);
    for (int k = 0; k < 4; k++) {
        tx[k].width = tx[k].height = N; tx[k].pitch = N * 4; tx[k].color = 0x12;
        tx[k].addr_u = tx[k].addr_v = 3; tx[k].levels = 1;
        tx[k].filter = (1u << 24) | (1u << 16);
        tx[k].offset = k ? posn_va : norm_va;
        b.textures[k] = &tx[k];
    }
    for (int i = 0; i < 6; i++) {
        v[i].x = c[i][0]; v[i].y = c[i][1]; v[i].z = z; v[i].rhw = 1; v[i].fog = 1;
        for (int k = 0; k < 4; k++) v[i].d0[k] = 1;
        for (int st = 0; st < 4; st++)
            for (int j = 0; j < 4; j++)
                v[i].tex[st][j] = dc->k[st][j][0] * c[i][0] + dc->k[st][j][1] * c[i][1]
                                + dc->k[st][j][2];
    }
    b.vertices = v; b.count = 6; b.state = &rs; b.combiner = &rc;
    be_draw(&sf, &b);
}

static int dot_selftest(uint32_t surf, uint32_t posn)
{
    enum { N = 16 };
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t norm = xbox_ContiguousAlloc(N * N * 4, 4096), zeta = xbox_ContiguousAlloc(N * N * 4, 4096);
    uint32_t px[N * N];
    int fail = 0;
    const uint32_t X = 0xFF7F0000u;                /* (1, 0, 0) by MINUS1_TO_1 */
    static const struct {
        const char *what; uint32_t prog, d, norm, maps; int eye;
        float k[4][4][3]; int ax, bx, ay, by;
    } cs[] = {
#define P(a, b, c, d) ((a) | ((b) << 5) | ((c) << 10) | ((d) << 15))
#define K0 { {1, 0, 0}, {0, 1, 0}, {0, 0, 0}, {0, 0, 1} }
#define ST1 { {1, 0, 2}, {0, 0, 0}, {0, 0, 0}, {0, 0, 1} }
#define ST2 { {0, 1, -3}, {0, 0, 0}, {0, 0, 0}, {0, 0, 1} }
#define ST3 { {0, 0, 7}, {0, 0, 0}, {0, 0, 0}, {0, 0, 1} }
        { "DOT_ST", P(1, 17, 9, 0), 10, 0xFF7F0000u, 3 | (3 << 4), 0,
          { K0, ST1, ST2, ST3 }, 1, 2, 1, -3 },
        { "DOT_ST, HILO_1", P(1, 17, 9, 0), 10, 0xFFFF0000u, 4 | (4 << 4), 0,
          { K0, { {1, 0, 2}, {0, 0, 50}, {0, 0, 0}, {0, 0, 1} },
                { {0, 0, 0}, {0, 0, 50}, {0, 1, -3}, {0, 0, 1} }, ST3 }, 1, 2, 1, -3 },
        { "DOT_STR_3D", P(1, 17, 17, 13), 11, 0xFF7F0000u, 0x333, 0,
          { K0, ST1, ST2, ST3 }, 1, 2, 1, -3 },
        { "DOT_STR_CUBE", P(1, 17, 17, 14), 11, 0xFF7F0000u, 0x333, 0,
          { K0, ST1, ST2, ST3 }, 1, 2, 1, -3 },
        { "DOT_RFLCT_DIFF", P(1, 17, 11, 12), 10, 0xFF7F0000u, 0x333, 0,
          { K0, ST1, ST2, ST3 }, 1, 2, 1, -3 },
        { "DOT_RFLCT_SPEC", P(1, 17, 17, 12), 11, 0xFF7F0000u, 0x333, 0,
          { K0, { {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {-1, 0, -2} },
                { {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, -1, 3} },
                { {0, 0, 2}, {0, 0, 0}, {0, 0, 0}, {0, 0, 1} } }, 1, 2, 1, -3 },
        { "DOT_RFLCT_SPEC_CONST", P(1, 17, 17, 18), 11, 0xFF7F0000u, 0x333, 1,
          { K0, { {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {-1, 0, -2} },
                { {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, -1, 3} },
                { {0, 0, 2}, {0, 0, 0}, {0, 0, 0}, {0, 0, 1} } }, 0, 5, 0, 9 },
        { "DPNDNT_AR", P(1, 15, 0, 0), 9, 0x58980000u, 0, 0, { K0, ST1, ST2, ST3 }, 0, 5, 0, 9 },
        { "DPNDNT_GB", P(1, 16, 0, 0), 9, 0xFF005898u, 0, 0, { K0, ST1, ST2, ST3 }, 0, 5, 0, 9 },
    };
    static const float eye[3] = { -5.0f, -9.0f, 1.0f };
    if (!norm || !zeta)
        return 1;
    for (size_t n = 0; n < sizeof cs / sizeof cs[0]; n++) {
        int bad = 0;
        DotCoords dc;
        memcpy(dc.k, cs[n].k, sizeof dc.k);
        for (int i = 0; i < N * N; i++) memcpy(mem + norm + 4u * i, &cs[n].norm, 4);
        nv2a_pb_exec_span(0);
        be_clear(&(Nv2aSurface){ .color_va = surf, .width = N, .height = N, .pitch = N * 4,
                                 .bytes_per_pixel = 4, .aa_sx = 1, .aa_sy = 1 },
                 NULL, 0xF0, 0xFF808080u, 0);
        dot_draw(surf, 0, norm, posn, cs[n].prog, cs[n].d, cs[n].maps, &dc,
                 cs[n].eye ? eye : NULL, 0.0f);
        if (!read_target16(surf, px)) return fail + 1;
        for (int y = 3; y < N - 3; y++)
            for (int x = 3; x < N - 3; x++) {
                int rx = (int)((px[16 * y + x] >> 16) & 0xFF) / 16, ry = (int)((px[16 * y + x] >> 8) & 0xFF) / 16;
                if (rx != cs[n].ax * x + cs[n].bx || ry != cs[n].ay * y + cs[n].by)
                    if (bad++ < 3)
                        fprintf(stderr, "[BUMPTEST]   %s (%d,%d): read texel (%d,%d)\n",
                                cs[n].what, x, y, rx, ry);
            }
        fprintf(stderr, "[BUMPTEST] %s: (8,8) = %08X, %s\n", cs[n].what, px[16 * 8 + 8],
                bad ? "FAIL" : "ok");
        fail += bad != 0;
    }
    /* DOT_ZW: depth (x + 0.5) / 16 against 0.5, LESS; the vertices' own 0.9
     * would fail everywhere. Then the same draw again (its depth was
     * written) and, on stage 3, w = 0 (depth 1): nothing passes. */
    {
        DotCoords dc = {{ K0, { {1.0f / 16, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 1} },
                              { {0, 0, 1}, {0, 0, 0}, {0, 0, 0}, {0, 0, 1} }, ST3 }};
        Nv2aSurface sf = { .color_va = surf, .width = N, .height = N, .pitch = N * 4,
                           .bytes_per_pixel = 4, .aa_sx = 1, .aa_sy = 1 };
        Nv2aRenderState zrs = {0};
        int ok1 = 1, ok2 = 1, ok3 = 1;
        zrs.zeta_va = zeta;
        for (int i = 0; i < N * N; i++) memcpy(mem + norm + 4u * i, &X, 4);
        nv2a_pb_exec_span(0);
        be_clear(&sf, &zrs, 0xF3, 0xFF808080u, 0x80000000u);
        dot_draw(surf, zeta, norm, posn, P(1, 17, 10, 0), 8, 0x33, &dc, NULL, 0.9f * 16777215.0f);
        read_target16(surf, px);
        for (int x = 0; x < N; x++)
            for (int y = 0; y < N; y++)
                if ((px[16 * y + x] == 0xFF7F0000u) != (x < 8)) ok1 = 0;
        fprintf(stderr, "[BUMPTEST] DOT_ZW: row 8 = %08X .. %08X | %08X .. %08X, %s\n",
                px[128], px[135], px[136], px[143], ok1 ? "ok" : "FAIL");
        be_clear(&sf, &zrs, 0xF0, 0xFF808080u, 0);
        dot_draw(surf, zeta, norm, posn, P(1, 17, 10, 0), 8, 0x33, &dc, NULL, 0.9f * 16777215.0f);
        read_target16(surf, px);
        for (int x = 0; x < N; x++) if (px[128 + x] != 0xFF808080u) ok2 = 0;
        fprintf(stderr, "[BUMPTEST] DOT_ZW depth written: %s\n", ok2 ? "ok" : "FAIL");
        be_clear(&sf, &zrs, 0xF3, 0xFF808080u, 0x80000000u);
        dc.k[2][0][0] = 1.0f / 16; dc.k[2][0][2] = 0;
        dc.k[3][0][2] = 0;
        dot_draw(surf, zeta, norm, posn, P(1, 0, 17, 10), 8, 0x333, &dc, NULL, 0.0f);
        read_target16(surf, px);
        for (int x = 0; x < N; x++) if (px[128 + x] != 0xFF808080u) ok3 = 0;
        fprintf(stderr, "[BUMPTEST] DOT_ZW stage 3, w = 0: %s\n", ok3 ? "ok" : "FAIL");
        fail += !ok1 + !ok2 + !ok3;
    }
#undef P
#undef K0
#undef ST1
#undef ST2
#undef ST3
    return fail;
}

/* Volume textures through this back end (the toolkit's tests/nv2a_volume on
 * the GPU): a swizzled A8R8G8B8 16 x 8 x 4 volume whose texels hold their own
 * position (red x * 16, green y * 16, blue z * 64), a DXT1 16 x 16 x 8 one
 * (block (bx, by) of slice z: r5 = bx * 4, g6 = by * 8, b5 = z * 2; two
 * groups of four slices), and an 8 x 8 x 4 two-level volume read at level 1
 * (4 x 4 x 2, alpha 0x80) by MIN_LOD_CLAMP 1. */
static uint32_t vol_posn(uint32_t x, uint32_t y, uint32_t z, uint32_t a)
{
    return (a << 24) | ((x * 16u) << 16) | ((y * 16u) << 8) | (z * 64u);
}

/* The DXT endpoint expansion (d3d8_swizzle.h d3d8_expand_channel). */
static uint32_t vol_expand(uint32_t v, uint32_t bits) { return v * 255u / ((1u << bits) - 1u); }

static uint32_t vol_swz(uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h, uint32_t d)
{
    uint32_t out = 0, ob = 0, bit;
    for (bit = 0; (1u << bit) < w || (1u << bit) < h || (1u << bit) < d; bit++) {
        if ((1u << bit) < w) out |= ((x >> bit) & 1u) << ob++;
        if ((1u << bit) < h) out |= ((y >> bit) & 1u) << ob++;
        if ((1u << bit) < d) out |= ((z >> bit) & 1u) << ob++;
    }
    return out;
}

static void vol_draw(uint32_t surf, uint32_t prog, uint32_t d, uint32_t maps,
                     const Nv2aTexture *tx[4], const DotCoords *dc)
{
    enum { N = 16 };
    Nv2aSurface sf = {0};
    Nv2aRenderState rs = {0};
    Nv2aCombiner rc = {0};
    Nv2aBatch b = {0};
    Nv2aVertex v[6] = {{0}};
    const float c[6][2] = { {0, 0}, {N, 0}, {N, N}, {0, 0}, {N, N}, {0, N} };
    sf.color_va = surf; sf.width = N; sf.height = N; sf.pitch = N * 4;
    sf.bytes_per_pixel = 4; sf.aa_sx = sf.aa_sy = 1;
    rs.color_mask = 0x01010101u; rs.depth_max = 16777215.0f;
    rs.stencil_func = 0x207;
    rs.stencil_fail = rs.stencil_zfail = rs.stencil_zpass = 0x1E00;
    rs.depth_func = 0x207;
    rc.stage_program = prog; rc.dot_mapping = maps;
    rc.final0 = d; rc.final1 = 0x20u << 8;
    for (int k = 0; k < 4; k++)
        b.textures[k] = tx[k];
    for (int i = 0; i < 6; i++) {
        v[i].x = c[i][0]; v[i].y = c[i][1]; v[i].rhw = 1; v[i].fog = 1;
        for (int k = 0; k < 4; k++) v[i].d0[k] = 1;
        for (int st = 0; st < 4; st++)
            for (int j = 0; j < 4; j++)
                v[i].tex[st][j] = dc->k[st][j][0] * c[i][0] + dc->k[st][j][1] * c[i][1]
                                + dc->k[st][j][2];
    }
    b.vertices = v; b.count = 6; b.state = &rs; b.combiner = &rc;
    be_draw(&sf, &b);
}

static int vol_selftest(uint32_t surf)
{
    enum { N = 16 };
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t vol = xbox_ContiguousAlloc(16 * 8 * 4 * 4, 4096);
    uint32_t dxt = xbox_ContiguousAlloc(16 * 8 * 8, 4096);
    uint32_t mip = xbox_ContiguousAlloc(8 * 8 * 4 * 4 + 4 * 4 * 2 * 4, 4096);
    uint32_t norm = xbox_ContiguousAlloc(N * N * 4, 4096);
    uint32_t px[N * N];
    int fail = 0;
    Nv2aTexture sw = {0}, dx = {0}, mp = {0}, nm = {0};
    const Nv2aTexture *tx[4] = { NULL, NULL, NULL, NULL };
    if (!vol || !dxt || !mip || !norm)
        return 1;
    for (uint32_t z = 0; z < 4; z++)
        for (uint32_t y = 0; y < 8; y++)
            for (uint32_t x = 0; x < 16; x++) {
                uint32_t w = vol_posn(x, y, z, 0xFF);
                memcpy(mem + vol + 4u * vol_swz(x, y, z, 16, 8, 4), &w, 4);
            }
    {
        uint32_t idx = 0;
        for (uint32_t g = 0; g < 2; g++)
            for (uint32_t by = 0; by < 4; by++)
                for (uint32_t bx = 0; bx < 4; bx++)
                    for (uint32_t s = 0; s < 4; s++) {
                        uint16_t c = (uint16_t)(((bx * 4) << 11) | ((by * 8) << 5) | ((g * 4 + s) * 2));
                        uint8_t blk[8] = { (uint8_t)c, (uint8_t)(c >> 8), (uint8_t)c,
                                           (uint8_t)(c >> 8), 0, 0, 0, 0 };
                        memcpy(mem + dxt + 8u * idx++, blk, 8);
                    }
    }
    for (uint32_t z = 0; z < 4; z++)
        for (uint32_t y = 0; y < 8; y++)
            for (uint32_t x = 0; x < 8; x++) {
                uint32_t w = vol_posn(x, y, z, 0xFF);
                memcpy(mem + mip + 4u * vol_swz(x, y, z, 8, 8, 4), &w, 4);
            }
    for (uint32_t z = 0; z < 2; z++)
        for (uint32_t y = 0; y < 4; y++)
            for (uint32_t x = 0; x < 4; x++) {
                uint32_t w = vol_posn(x, y, z, 0x80);
                memcpy(mem + mip + 1024u + 4u * vol_swz(x, y, z, 4, 4, 2), &w, 4);
            }
    for (int i = 0; i < N * N; i++) {
        uint32_t X = 0xFF7F0000u;
        memcpy(mem + norm + 4u * i, &X, 4);
    }
    nv2a_pb_exec_span(0);
    sw.offset = vol; sw.width = 16; sw.height = 8; sw.depth = 4; sw.volume = 1;
    sw.color = 0x06; sw.levels = 1; sw.normalized = 1;
    sw.addr_u = sw.addr_v = 1; sw.addr_p = 1;
    sw.filter = (1u << 24) | (1u << 16);
    dx = sw; dx.offset = dxt; dx.color = 0x0C; dx.height = 16; dx.depth = 8;
    mp = sw; mp.offset = mip; mp.width = 8; mp.height = 8; mp.levels = 2;
    mp.filter = (1u << 24) | (3u << 16);              /* MIN: nearest mip, nearest */
    mp.control0 = (256u << 18) | (256u << 6);          /* LOD clamped to 1 */
    nm.offset = norm; nm.width = nm.height = N; nm.pitch = N * 4; nm.color = 0x12;
    nm.addr_u = nm.addr_v = 3; nm.levels = 1; nm.filter = (1u << 24) | (1u << 16);
#define P(a, b, c, d) ((a) | ((b) << 5) | ((c) << 10) | ((d) << 15))
    for (int n = 0; n < 17; n++) {
        DotCoords dc;
        const char *what;
        char name[48];
        uint32_t prog = P(2, 0, 0, 0), d = 8, maps = 0;
        int k = 0, tol = 0, bad = 0, kind = 0;
        memset(&dc, 0, sizeof dc);
        for (int st = 0; st < 4; st++) dc.k[st][3][2] = 1;
        dc.k[0][0][0] = 1.0f / 16; dc.k[0][1][1] = 1.0f / 8;     /* s = x / 16, t = y / 8 */
        sw.addr_p = 1; sw.filter = (1u << 24) | (1u << 16);
        tx[0] = &sw; tx[1] = tx[2] = tx[3] = NULL;
        if (n < 4) {                                   /* PROJECT3D, slice n */
            k = n; dc.k[0][2][2] = (n + 0.5f) / 4;
            snprintf(name, sizeof name, "volume slice %d", n); what = name;
        } else if (n == 4) {                           /* q = 2 */
            k = 2; for (int j = 0; j < 4; j++) for (int i = 0; i < 3; i++) dc.k[0][j][i] *= 2;
            dc.k[0][2][2] = 2 * 2.5f / 4; dc.k[0][3][2] = 2; what = "volume q = 2";
        } else if (n == 5) {                           /* r wraps */
            k = 1; dc.k[0][2][2] = 5.5f / 4; what = "volume r wraps";
        } else if (n == 6) {                           /* r clamps */
            k = 3; dc.k[0][2][2] = 5.5f / 4; sw.addr_p = 3; what = "volume r clamps";
        } else if (n == 7) {                           /* TENT across slices 1 and 2 */
            dc.k[0][2][2] = 0.5f; sw.addr_p = 3; sw.filter = (2u << 24) | (2u << 16);
            kind = 1; tol = 1; what = "volume TENT";
        } else if (n < 16) {                           /* DXT1, 8 slices */
            k = n - 8; tx[0] = &dx; kind = 2;
            dc.k[0][1][1] = 1.0f / 16; dc.k[0][2][2] = (k + 0.5f) / 8;
            snprintf(name, sizeof name, "volume DXT1 slice %d", k); what = name;
        } else {                                       /* DOT_STR_3D, n = (s, t, 3.5 / 4) */
            k = 3; prog = P(1, 17, 17, 13); d = 11; maps = 0x333;
            tx[0] = &nm; tx[3] = &sw;
            memset(&dc, 0, sizeof dc);
            for (int st = 0; st < 4; st++) dc.k[st][3][2] = 1;
            dc.k[1][0][0] = 1.0f / 16; dc.k[2][0][1] = 1.0f / 8; dc.k[3][0][2] = 3.5f / 4;
            what = "volume DOT_STR_3D";
        }
        be_clear(&(Nv2aSurface){ .color_va = surf, .width = N, .height = N, .pitch = N * 4,
                                 .bytes_per_pixel = 4, .aa_sx = 1, .aa_sy = 1 },
                 NULL, 0xF0, 0xFF808080u, 0);
        vol_draw(surf, prog, d, maps, tx, &dc);
        if (!read_target16(surf, px)) return fail + 1;
        for (int y = 2; y < N - 2; y++)
            for (int x = 2; x < N - 2; x++) {
                uint32_t want, got = px[16 * y + x];
                if (kind == 1)
                    want = 0xFF000000u | ((uint32_t)x * 16u << 16) | (((uint32_t)y & 7) * 16u << 8) | 96u;
                else if (kind == 2) {
                    uint32_t r = (uint32_t)x / 4 * 4, g = (uint32_t)y / 4 * 8, b = (uint32_t)k * 2;
                    want = 0xFF000000u | (vol_expand(r, 5) << 16)
                         | (vol_expand(g, 6) << 8) | vol_expand(b, 5);
                } else
                    want = vol_posn((uint32_t)x, (uint32_t)y & 7, (uint32_t)k, 0xFF);
                for (int c = 0; c < 32; c += 8) {
                    int dlt = (int)((got >> c) & 0xFF) - (int)((want >> c) & 0xFF);
                    if (dlt > tol || dlt < -tol) {
                        if (bad++ < 3)
                            fprintf(stderr, "[BUMPTEST]   %s (%d,%d): %08X, want %08X\n",
                                    what, x, y, got, want);
                        break;
                    }
                }
            }
        fprintf(stderr, "[BUMPTEST] %s: (8,8) = %08X, %s\n", what, px[16 * 8 + 8],
                bad ? "FAIL" : "ok");
        fail += bad != 0;
    }
    /* BRDF on stage 2 (tests/nv2a_volume's case): eye elevation (x + .5) / 16
     * on stage 0, light elevation (y + .5) / 8 and azimuth (k + .5) / 4 on
     * stage 1, k = (x + y) & 3; eye azimuth 0 -> slice 3 - k. */
    {
        uint32_t eye = xbox_ContiguousAlloc(N * N * 4, 4096), lit = xbox_ContiguousAlloc(N * N * 4, 4096);
        Nv2aTexture et = nm, lt = nm;
        DotCoords dc;
        int bad = 0;
        if (!eye || !lit) return fail + 1;
        for (uint32_t i = 0; i < N * N; i++) {
            uint32_t x = i % N, y = i / N, k = (x + y) & 3;
            uint32_t eh = (uint32_t)((x + 0.5) / 16 * 65535.0 + 0.5);
            uint32_t lh = (uint32_t)(((y & 7) + 0.5) / 8 * 65535.0 + 0.5);
            uint32_t ll = (uint32_t)((k + 0.5) / 4 * 65535.0 + 0.5);
            uint32_t ew = eh << 16, lw = (lh << 16) | ll;
            memcpy(mem + eye + 4u * i, &ew, 4);
            memcpy(mem + lit + 4u * i, &lw, 4);
        }
        nv2a_pb_exec_span(0);
        et.offset = eye; lt.offset = lit;
        sw.addr_p = 1; sw.filter = (1u << 24) | (1u << 16);
        tx[0] = &et; tx[1] = &lt; tx[2] = &sw; tx[3] = NULL;
        memset(&dc, 0, sizeof dc);
        for (int st = 0; st < 4; st++) dc.k[st][3][2] = 1;
        dc.k[0][0][0] = dc.k[1][0][0] = 1; dc.k[0][1][1] = dc.k[1][1][1] = 1;
        be_clear(&(Nv2aSurface){ .color_va = surf, .width = N, .height = N, .pitch = N * 4,
                                 .bytes_per_pixel = 4, .aa_sx = 1, .aa_sy = 1 },
                 NULL, 0xF0, 0xFF808080u, 0);
        vol_draw(surf, 1 | (1u << 5) | (8u << 10), 10, 0, tx, &dc);
        if (!read_target16(surf, px)) return fail + 1;
        for (int y = 2; y < N - 2; y++)
            for (int x = 2; x < N - 2; x++) {
                uint32_t want = vol_posn((uint32_t)x, (uint32_t)y & 7, 3u - (((uint32_t)x + (uint32_t)y) & 3u), 0xFF);
                if (px[16 * y + x] != want && bad++ < 3)
                    fprintf(stderr, "[BUMPTEST]   BRDF (%d,%d): %08X, want %08X\n",
                            x, y, px[16 * y + x], want);
            }
        fprintf(stderr, "[BUMPTEST] BRDF: (8,8) = %08X, %s\n", px[16 * 8 + 8], bad ? "FAIL" : "ok");
        fail += bad != 0;
    }
    /* Level 1 of the two-level volume: s = x / 16 -> texel x / 4, slice r. */
    for (int k = 0; k < 2; k++) {
        DotCoords dc;
        int bad = 0;
        memset(&dc, 0, sizeof dc);
        for (int st = 0; st < 4; st++) dc.k[st][3][2] = 1;
        dc.k[0][0][0] = 1.0f / 16; dc.k[0][1][1] = 1.0f / 16; dc.k[0][2][2] = (k + 0.5f) / 2;
        tx[0] = &mp; tx[1] = tx[2] = tx[3] = NULL;
        be_clear(&(Nv2aSurface){ .color_va = surf, .width = N, .height = N, .pitch = N * 4,
                                 .bytes_per_pixel = 4, .aa_sx = 1, .aa_sy = 1 },
                 NULL, 0xF0, 0xFF808080u, 0);
        vol_draw(surf, P(2, 0, 0, 0), 8, 0, tx, &dc);
        if (!read_target16(surf, px)) return fail + 1;
        for (int y = 2; y < N - 2; y++)
            for (int x = 2; x < N - 2; x++) {
                uint32_t want = vol_posn((uint32_t)x / 4, (uint32_t)y / 4, (uint32_t)k, 0x80);
                want = (want & 0x00FFFFFFu) | 0xFF000000u;   /* final alpha is 1 */
                if (px[16 * y + x] != want && bad++ < 3)
                    fprintf(stderr, "[BUMPTEST]   volume level 1 (%d,%d): %08X, want %08X\n",
                            x, y, px[16 * y + x], want);
            }
        fprintf(stderr, "[BUMPTEST] volume level 1, slice %d: (8,8) = %08X, %s\n", k,
                px[16 * 8 + 8], bad ? "FAIL" : "ok");
        fail += bad != 0;
    }
#undef P
    return fail;
}

/* Cube maps filtered across face edges. Direct3D 10+ hardware always filters
 * TextureCube seamlessly (the toolkit's rasteriser does so only with
 * RECOMP_TEX_CUBE_SEAMLESS=1, tests/nv2a_mip2d "seamless"). An 8 x 8 cube, one
 * level, texel (x, y) of face f red x * 32, green y * 32, blue f * 40 (+X 0,
 * -Y 120, +Z 160); TENT; CUBEMAP on stage 0 at one direction for every pixel.
 *   - Edge: +Z at s = 1 - 1/64 (u = 7.875), t = 0.4: column 7 of +Z weighs
 *     .625, the column past the edge .375 -- +X's column 0 when seamless:
 *     blue 100 (160 if the face were filtered on its own). Checked.
 *   - Corner: s = t = 1 - 1/64: the texel past both edges has no face; GPUs
 *     differ (the three corner texels' average: blue 104, green 161; one
 *     face: +X 91 / 172, -Y 108 / 140). Reported, not checked.
 *   - The same with the anisotropic sampler (CONTROL0 LOG_MAX_ANISO 3 = 8x,
 *     MIN TENT_NEARESTLOD): the edge direction again (one tap: blue 100), and
 *     a footprint 4 texels long centred 1 texel inside +Z (u = 7): a single
 *     bilinear read there stays on +Z (blue 160), so only taps spread along
 *     the footprint reach +X, about a quarter of them: blue ~120. The tap
 *     layout is the GPU's own, so +-25. Read at pixel 9, whose partner in
 *     the 2 x 2 quad (pixel 8, u = 3) is on +Z too: with the partner on +X
 *     an NVIDIA GPU (10DE:1E81) took a single tap (2026-12-20).
 *   - The same footprint with the plain sampler, the control: blue 160. */
static int cube_selftest(uint32_t surf)
{
    enum { N = 16, S = 8 };
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    Nv2aTexture cb = {0};
    const Nv2aTexture *tx[4] = { &cb, NULL, NULL, NULL };
    uint32_t stride, cube, px[N * N], got;
    DotCoords dc;
    int fail = 0, b, g;
    const float in = 1.0f - 1.0f / 64.0f;

    cb.width = cb.height = S; cb.color = 0x06; cb.levels = 1; cb.normalized = 1; cb.cube = 1;
    cb.addr_u = cb.addr_v = 3;
    cb.filter = (2u << 24) | (2u << 16);                 /* TENT */
    stride = nv2a_backend_texture_face_stride(&cb);
    cube = xbox_ContiguousAlloc(6 * stride, 4096);
    if (!cube)
        return 1;
    cb.offset = cube;
    for (uint32_t f = 0; f < 6; f++)
        for (uint32_t y = 0; y < S; y++)
            for (uint32_t x = 0; x < S; x++) {
                uint32_t w = 0xFF000000u | ((x * 32u) << 16) | ((y * 32u) << 8) | (f * 40u);
                memcpy(mem + cube + f * stride + 4u * vol_swz(x, y, 0, S, S, 1), &w, 4);
            }
    nv2a_pb_exec_span(0);
    for (int n = 0; n < 5; n++) {
        float t = n == 1 ? in : 0.4f;
        if (n >= 2) {                                      /* anisotropic */
            cb.filter = (2u << 24) | (4u << 16);
            cb.control0 = n == 4 ? 0 : 3u << 4;
        }
        memset(&dc, 0, sizeof dc);
        for (int st = 0; st < 4; st++) dc.k[st][3][2] = 1;
        dc.k[0][0][2] = 2.0f * in - 1.0f;                 /* +Z: (2s - 1, 1 - 2t, 1) */
        dc.k[0][1][2] = 1.0f - 2.0f * t;
        dc.k[0][2][2] = 1.0f;
        if (n >= 3) {                                      /* x: +1 a pixel = 4 texels */
            dc.k[0][0][0] = 1.0f;
            dc.k[0][0][2] = 0.75f - 9.5f;                  /* pixel 9's centre: u = 7 */
        }
        be_clear(&(Nv2aSurface){ .color_va = surf, .width = N, .height = N, .pitch = N * 4,
                                 .bytes_per_pixel = 4, .aa_sx = 1, .aa_sy = 1 },
                 NULL, 0xF0, 0xFF808080u, 0);
        vol_draw(surf, 3, 8, 0, tx, &dc);
        if (!read_target16(surf, px))
            return fail + 1;
        got = px[16 * 8 + (n >= 3 ? 9 : 8)];
        b = (int)(got & 0xFF); g = (int)((got >> 8) & 0xFF);
        if (n >= 2) {
            int want = n == 2 ? 100 : n == 3 ? 120 : 160, tol = n == 3 ? 25 : 2;
            int ok = abs(b - want) <= tol;
            fprintf(stderr, "[BUMPTEST] cube %s: (%d,8) = %08X, blue %d (want %d +-%d), %s\n",
                    n == 2 ? "anisotropic edge, one tap"
                    : n == 3 ? "anisotropic footprint across the edge"
                             : "same footprint, plain sampler (control)",
                    n >= 3 ? 9 : 8, got, b, want, tol, ok ? "ok" : "FAIL");
            fail += !ok;
        } else if (!n) {
            int ok = abs(b - 100) <= 2;
            fprintf(stderr, "[BUMPTEST] cube seamless edge (+Z -> +X): (8,8) = %08X, blue %d "
                    "(want 100; 160 = face on its own), %s\n", got, b, ok ? "ok" : "FAIL");
            fail += !ok;
        } else {
            const char *rule = abs(b - 104) <= 2 && abs(g - 161) <= 2 ? "three-texel average"
                             : abs(b - 91) <= 2 && abs(g - 172) <= 2 ? "one face (+X)"
                             : abs(b - 108) <= 2 && abs(g - 140) <= 2 ? "one face (-Y)"
                             : abs(b - 160) <= 2 ? "not seamless" : "other";
            fprintf(stderr, "[BUMPTEST] cube seamless corner: (8,8) = %08X, blue %d green %d: "
                    "%s (reported, not checked)\n", got, b, g, rule);
        }
    }
    return fail;
}

static void bump_selftest(void)
{
    enum { N = 16 };
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t surf = xbox_ContiguousAlloc(N * N * 4, 4096);
    uint32_t bump = xbox_ContiguousAlloc(N * N * 4, 4096);
    uint32_t posn = xbox_ContiguousAlloc(N * N * 4, 4096);
    int fail = 0;
    if (!surf || !bump || !posn) {
        fprintf(stderr, "[BUMPTEST] no guest memory\n");
        ExitProcess(2);
    }
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            uint32_t w = 0xFF000055u | ((uint32_t)(x * 16) << 16) | ((uint32_t)(y * 16) << 8);
            memcpy(mem + posn + 4u * (y * N + x), &w, 4);
        }
#define FILL(du, dv, lum) for (int i = 0; i < N * N; i++) { \
        uint32_t w = 0xFF000000u | ((uint32_t)(lum) << 16) | ((uint32_t)(dv) << 8) | (du); \
        memcpy(mem + bump + 4u * i, &w, 4); } nv2a_pb_exec_span(0); /* new bytes: hashes again */
    {
        const float M1[4] = { 2, 0, 0, 3 }, M2[4] = { 0, 2, 3, 0 }, M3[4] = { 5, 5, 5, 5 };
        const float MI[4] = { 1, 0, 0, 1 }, MS[4] = { 1, 0, 0, 2 };
        FILL(127, 0x81, 0);
        fail += bump_selftest_case("bump diagonal", surf, bump, posn, 1 | (6u << 5), 0, 1,
                                   M1, 0, 0, 2, -3, 1.0f);
        fail += bump_selftest_case("bump off-diagonal", surf, bump, posn, 1 | (6u << 5), 0, 1,
                                   M2, 0, 0, -3, 2, 1.0f);
        FILL(0, 0, 0);
        fail += bump_selftest_case("bump zero", surf, bump, posn, 1 | (6u << 5), 0, 1,
                                   M3, 0, 0, 0, 0, 1.0f);
        FILL(127, 0, 128);
        fail += bump_selftest_case("lum", surf, bump, posn, 1 | (7u << 5), 0, 1,
                                   MI, 2.0f, 0.25f, 1, 0, 2.0f * 128.0f / 255.0f + 0.25f);
        FILL(0x81, 127, 0);
        fail += bump_selftest_case("stage 2 from stage 1", surf, bump, posn,
                                   1 | (1u << 5) | (6u << 10), 1u << 16, 2, MS, 0, 0, -1, 2, 1.0f);
    }
#undef FILL
    fail += dot_selftest(surf, posn);
    fail += vol_selftest(surf);
    fail += cube_selftest(surf);
    fprintf(stderr, "[BUMPTEST] %s\n", fail ? "FAILED" : "all ok");
    fflush(stderr);
    ExitProcess(fail ? 1 : 0);
}

/* NFL_SHOT="<frame>:<file.bmp>[,<frame>:<file.bmp>...]" */
static void maybe_save_frame(const Target *show)
{
    const char *spec = getenv("NFL_SHOT");
    char buf[16384], *tok, *ctx = NULL;
    if (!spec || !show)
        return;
    strncpy(buf, spec, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        char *colon = strchr(tok, ':');
        /* allow drive letters: the first ':' after the frame number */
        if (colon && (uint32_t)strtoul(tok, NULL, 10) == s_frame)
            save_target_bmp(show, colon + 1);
    }
}

/* NFL_GAMMA_SELFTEST=1: the present blit run on a 256 x 1 ramp of every 8-bit
 * value (R = i, G = 255 - i, B = (i * 7) & 255) with a non-linear ramp set;
 * each output must be that channel's ramp entry. */
static void gamma_selftest(void)
{
    uint8_t ramp[3 * 256], saved[3 * 256];
    uint32_t src[256];
    D3D11_TEXTURE2D_DESC d = {0};
    D3D11_SUBRESOURCE_DATA init = {src, sizeof src, 0};
    ID3D11Texture2D *in = NULL, *out = NULL, *stage = NULL;
    ID3D11ShaderResourceView *srv = NULL, *none = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    D3D11_VIEWPORT vp = {0, 0, 256, 1, 0, 1};
    D3D11_MAPPED_SUBRESOURCE m;
    int fail = 0;
    memcpy(saved, s_gamma, sizeof saved);
    for (int i = 0; i < 256; i++) {
        ramp[i] = (uint8_t)(255.0 * pow(i / 255.0, 2.2) + 0.5);
        ramp[256 + i] = (uint8_t)(255 - i);
        ramp[512 + i] = (uint8_t)(i < 128 ? 0 : 255);
        src[i] = (uint32_t)((i * 7) & 255) | (uint32_t)(255 - i) << 8 | (uint32_t)i << 16 | 0xFF000000u;
    }
    gfx_set_gamma(ramp);
    gamma_upload();
    d.Width = 256; d.Height = 1; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device_CreateTexture2D(s_dev, &d, &init, &in);
    ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)in, NULL, &srv);
    d.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &out);
    ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)out, NULL, &rtv);
    d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &stage);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_blit_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &srv);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 8, 1, &s_gamma_srv);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_sampler);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 8, 1, &none);
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)stage, (ID3D11Resource *)out);
    if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)stage, 0, D3D11_MAP_READ, 0, &m))) {
        const uint8_t *p = (const uint8_t *)m.pData;
        for (int i = 0; i < 256; i++) {
            int want[3] = {ramp[512 + ((i * 7) & 255)], ramp[256 + 255 - i], ramp[i]};  /* B, G, R */
            for (int c = 0; c < 3; c++)
                if (abs((int)p[4 * i + c] - want[c]) > 1) {
                    if (fail < 8)
                        fprintf(stderr, "[GAMMATEST] texel %d channel %c: got %u want %d\n",
                                i, "BGR"[c], p[4 * i + c], want[c]);
                    fail++;
                }
        }
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)stage, 0);
    } else
        fail = 1;
    gfx_set_gamma(saved);
    if (stage) ID3D11Texture2D_Release(stage);
    if (rtv) ID3D11RenderTargetView_Release(rtv);
    if (out) ID3D11Texture2D_Release(out);
    if (srv) ID3D11ShaderResourceView_Release(srv);
    if (in) ID3D11Texture2D_Release(in);
    fprintf(stderr, "[GAMMATEST] %s (768 values, %d wrong)\n", fail ? "FAILED" : "all ok", fail);
    fflush(stderr);
    ExitProcess(fail ? 1 : 0);
}

void gfx_present(void)
{
    {
        static int gt = -1;
        if (gt < 0) gt = getenv("NFL_GAMMA_SELFTEST") != NULL;
        if (gt && s_dev)
            gamma_selftest();
    }
    {
        static int bt = -1;
        if (bt < 0) bt = getenv("NFL_BUMP_SELFTEST") != NULL;
        if (bt)
            bump_selftest();
    }
    Target *show = NULL;
    if (!s_dev)
        return;
    show = target_by_va(s_display_va);
    if (!show || !show->draws_this_frame) {
        for (int i = 0; i < s_ntargets; i++)
            if (!show || s_targets[i].draws_this_frame > show->draws_this_frame)
                show = &s_targets[i];
    }
    {
        /* The picture in the window: 4:3 or 16:9 with black bars, or filling
         * it (NFL_ASPECT). */
        const float room = (float)(s_sc_h - ticker_height((int)s_sc_h));    /* (the ticker is under it) */
        D3D11_VIEWPORT vp = {0, 0, (float)s_sc_w, room, 0, 1};
        float black[4] = {0, 0, 0, 1};
        if (s_aspect > 0 && s_sc_h) {
            if (vp.Width / vp.Height > s_aspect) {
                vp.Width = (float)(int)(vp.Height * s_aspect + 0.5f);
                vp.TopLeftX = (float)(int)(((float)s_sc_w - vp.Width) / 2);
            } else {
                vp.Height = (float)(int)(vp.Width / s_aspect + 0.5f);
                vp.TopLeftY = (float)(int)((room - vp.Height) / 2);
            }
        }
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_back_rtv, NULL);
        ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s_back_rtv, black);
        ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
        target_resolve(show);
        if (show) {
            ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
            ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
            ID3D11DeviceContext_RSSetState(s_ctx, NULL);
            ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
            ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
            ID3D11DeviceContext_PSSetShader(s_ctx, s_blit_ps, NULL, 0);
            gamma_upload();
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &show->srv);
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 8, 1, &s_gamma_srv);
            ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_sampler);
            gt_before();
            ID3D11DeviceContext_Draw(s_ctx, 3, 0);
            gt_after_kind('B', 0);
            {
                ID3D11ShaderResourceView *none = NULL;
                ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
                ID3D11DeviceContext_PSSetShaderResources(s_ctx, 8, 1, &none);
            }
        }
    }
    ticker_draw(s_dev, s_ctx, (int)s_sc_w, (int)s_sc_h);
    net_overlay(s_dev, s_ctx, (int)s_sc_w, (int)s_sc_h);
    if (s_ps_mode == 3) pc_check(show);
    maybe_save_frame(show);
    /* NFL_WINDOW_SHOT=<frame>:<file.bmp>[|<frame>:<file.bmp>..] (up to 8): the
     * window's picture as shown (the aspect ratio, bars); NFL_ESCAPE_AT=<frame>:
     * an Escape key press then (testing the way back to the launcher). */
    {
        static int ws = -1; static unsigned wf[8], ef; static char wpath[8][512];
        if (ws < 0) {
            const char *e = getenv("NFL_WINDOW_SHOT");
            ws = 0;
            while (e && *e && ws < 8) {
                char item[600];
                size_t len = strcspn(e, "|");
                snprintf(item, sizeof item, "%.*s", (int)(len < 599 ? len : 599), e);
                if (sscanf(item, "%u:%511[^\n]", &wf[ws], wpath[ws]) == 2)
                    ws++;
                e += len;
                if (*e == '|')
                    e++;
            }
            e = getenv("NFL_ESCAPE_AT");
            ef = e ? (unsigned)atoi(e) : 0;
            if (e) _putenv_s("NFL_ESCAPE_AT", "");   /* not for the next process */
        }
        for (int k = 0; k < ws; k++)
            if (s_frame == wf[k])
                gfx_save_backbuffer_bmp(wpath[k]);
        if (s_shot_next[0]) {
            gfx_save_backbuffer_bmp(s_shot_next);
            s_shot_next[0] = 0;
        }
        /* NFL_RESIZE_AT=<frame>:<w>x<h>|full|window,...: the window resized
         * then (testing the resolution following it). */
        {
            static const char *rz = (const char *)1;
            if (rz == (const char *)1) {
                rz = getenv("NFL_RESIZE_AT");
                if (rz) { static char keep[512]; snprintf(keep, sizeof keep, "%s", rz); rz = keep;
                          _putenv_s("NFL_RESIZE_AT", ""); }
            }
            for (const char *q = rz; q && *q; ) {
                unsigned f = 0, w = 0, h = 0;
                char what[16] = "";
                if (sscanf(q, "%u:%15[^,]", &f, what) == 2 && f == s_frame) {
                    if (!strcmp(what, "full"))
                        gfx_apply_window(0, 0, 1);
                    else if (sscanf(what, "%ux%u", &w, &h) == 2)
                        gfx_apply_window((int)w, (int)h, 0);
                    fprintf(stderr, "[GFX] test resize at frame %u: %s\n", f, what);
                }
                q = strchr(q, ',');
                if (q) q++;
            }
        }
        if (ef && s_frame == ef) {
            SDL_Event k;
            memset(&k, 0, sizeof k);
            k.type = SDL_EVENT_KEY_DOWN;
            k.key.key = SDLK_ESCAPE;
            k.key.down = true;
            SDL_PushEvent(&k);
        }
    }
    if (getenv("NFL_TRACE_D3D") && (s_frame < 5 || s_frame % 120 == 0)) {
        fprintf(stderr, "[GFX] frame %u: shown %08X;", s_frame,
                show ? show->color_va : 0);
        for (int i = 0; i < s_ntargets; i++)
            fprintf(stderr, " %08X:%u", s_targets[i].color_va,
                    s_targets[i].draws_this_frame);
        {
            double now = qpc_now();
            if (s_t_frame > 0 && s_frame % 120 == 0)
                fprintf(stderr, " | 120 frames %.2f s: decode %.2f s (%u), draw %.2f s, present %.2f s",
                        now - s_t_frame, s_t_decode, s_n_decode, s_t_draw, s_t_present);
            if (s_frame % 120 == 0) {
                s_t_frame = now;
                s_t_decode = s_t_draw = s_t_present = 0;
                s_n_decode = 0;
            }
        }
        fprintf(stderr, "\n");
    }
    {
        static int on = -1;
        double sum = s_tm.dec + s_tm.fnv + s_tm.create + s_tm.up;
        if (on < 0) on = getenv("NFL_FRAME_LOG") != NULL;
        if (on && sum > 0.003)
            fprintf(stderr, "[TEXF] %u: %u misses (%u same) %u ktexels | decode %.2f hash %.2f"
                    " create %.2f upload %.2f ms\n", s_frame, s_tm.n, s_tm.same,
                    s_tm.texels >> 10, s_tm.dec * 1e3, s_tm.fnv * 1e3, s_tm.create * 1e3,
                    s_tm.up * 1e3);
        memset(&s_tm, 0, sizeof s_tm);
    }
    {
        /* Present without waiting for the display's vsync. The game paces
         * itself on its own 60 Hz vblank; waiting here as well tied the GPU
         * thread to the monitor's clock (59.95 Hz on the test machine), and a
         * present that missed the compositor blocked 19-23 ms, past the
         * game's callback, so the game missed a vblank (a 33 ms frame, 8 to 45
         * a run). The swap chain is the flip model without
         * DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING, so interval 0 never tears: the
         * compositor shows whole frames, at worst a newer one in place of an
         * older. NFL_PRESENT_SYNC=1: wait for vsync as before. */
        static int sync = -1;
        double t0 = qpc_now();
        if (sync < 0) {
            const char *e = getenv("NFL_PRESENT_SYNC");
            sync = e ? atoi(e) : 0;
        }
        gt_frame_end();
        IDXGISwapChain1_Present(s_swap, (UINT)sync, 0);
        s_t_present += qpc_now() - t0;
    }
    for (int i = 0; i < s_ntargets; i++)
        s_targets[i].draws_this_frame = 0;
    s_frame++;
    gt_frame_begin();
    pump_events();
    rescale_check();
}
