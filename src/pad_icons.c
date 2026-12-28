/* Button pictures for Nintendo Switch and PlayStation controllers.
 *
 * The game keeps its Xbox buttons on four small sheets. They are known by their texels; the sheet the game made stays
 * as it is (gfx_d3d11.c draws with a copy), and in the copy only the buttons are drawn over, from the shapes below.
 * A picture stands for the button in that place on the controller (input_sdl.c): the Xbox's A is the Switch's B and
 * the PlayStation's cross. White / Black = the shoulder buttons, L / R = the triggers. The sticks and the D-pad are
 * right for every controller. */
#include "pad_icons.h"

#include <math.h>
#include <string.h>

const char *const nfl_icons_names[NFL_ICONS_COUNT] = {"auto", "xbox", "switch", "ps5", "ps4", "ps3"};

int nfl_icons_from_name(const char *name)
{
    for (int i = 0; name && i < NFL_ICONS_COUNT; i++)
        if (!strcmp(name, nfl_icons_names[i]))
            return i;
    return NFL_ICONS_AUTO;
}

/* ── Shapes ─────────────────────────────────────────────────────────────
 * In the sheet's own texels; every edge is smoothed over one texel of the
 * larger copy. */

typedef struct { uint32_t *px; int w, h, k; } Canvas;

static void put(uint32_t *p, float r, float g, float b, float a)
{
    float ba = (*p >> 24) / 255.0f, o = a + ba * (1 - a), c[3] = {r, g, b};
    uint32_t v = (uint32_t)(o * 255 + 0.5f) << 24;
    if (a <= 0 || o <= 0) return;
    for (int i = 0; i < 3; i++) {
        float d = ((*p >> (16 - 8 * i)) & 255) / 255.0f;
        float m = (c[i] * a + d * ba * (1 - a)) / o;
        v |= (uint32_t)((m < 0 ? 0 : m > 1 ? 1 : m) * 255 + 0.5f) << (16 - 8 * i);
    }
    *p = v;
}

/* Everything inside a distance (< 0 inside) in one colour; shade: lighter to the top left, darker to the bottom
 * right, by that much over `size`. */
typedef float (*Dist)(float x, float y, const float *q);
static void fill(Canvas *c, Dist d, const float *q, const float box[4], uint32_t rgb, float shade, float size)
{
    int x0 = (int)floorf((box[0] - 1) * c->k), x1 = (int)ceilf((box[2] + 1) * c->k);
    int y0 = (int)floorf((box[1] - 1) * c->k), y1 = (int)ceilf((box[3] + 1) * c->k);
    float mx = (box[0] + box[2]) / 2, my = (box[1] + box[3]) / 2;
    x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > c->w ? c->w : x1; y1 = y1 > c->h ? c->h : y1;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            float fx = (x + 0.5f) / c->k, fy = (y + 0.5f) / c->k;
            float a = 0.5f - d(fx, fy, q) * c->k, s;
            if (a <= 0) continue;
            s = shade ? 1 - shade * ((fx - mx) * 0.5f + (fy - my) * 0.87f) / size : 1;
            put(&c->px[y * c->w + x], (rgb >> 16 & 255) / 255.0f * s, (rgb >> 8 & 255) / 255.0f * s,
                (rgb & 255) / 255.0f * s, a > 1 ? 1 : a);
        }
}

static float d_disc(float x, float y, const float *q) { return hypotf(x - q[0], y - q[1]) - q[2]; }
static float d_ring(float x, float y, const float *q) { return fabsf(hypotf(x - q[0], y - q[1]) - q[2]) - q[3]; }
/* q: x0 y0 x1 y1, the corners' radius at the top and at the bottom */
static float d_box(float x, float y, const float *q)
{
    float cy = (q[1] + q[3]) / 2, r = y < cy ? q[4] : q[5];
    float dx = fabsf(x - (q[0] + q[2]) / 2) - (q[2] - q[0]) / 2 + r, dy = fabsf(y - cy) - (q[3] - q[1]) / 2 + r;
    return hypotf(dx > 0 ? dx : 0, dy > 0 ? dy : 0) + (dx > dy ? (dx < 0 ? dx : 0) : (dy < 0 ? dy : 0)) - r;
}
/* q: the number of points, half the width, x y x y ...: a line through them */
static float d_line(float x, float y, const float *q)
{
    float best = 1e9f;
    for (int i = 0; i + 1 < (int)q[0]; i++) {
        const float *a = q + 2 + 2 * i;
        float vx = a[2] - a[0], vy = a[3] - a[1], l = vx * vx + vy * vy;
        float t = l > 0 ? ((x - a[0]) * vx + (y - a[1]) * vy) / l : 0;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        t = hypotf(x - a[0] - t * vx, y - a[1] - t * vy);
        if (t < best) best = t;
    }
    return best - q[1];
}

static void disc(Canvas *c, float x, float y, float r, uint32_t rgb, float shade)
{
    fill(c, d_disc, (float[]){x, y, r}, (float[]){x - r, y - r, x + r, y + r}, rgb, shade, r);
}

static void line(Canvas *c, const float *pt, int n, float width, uint32_t rgb)
{
    float q[2 + 2 * 16] = {(float)n, width / 2}, b[4] = {1e9f, 1e9f, -1e9f, -1e9f};
    for (int i = 0; i < n; i++) {
        float x = q[2 + 2 * i] = pt[2 * i], y = q[3 + 2 * i] = pt[2 * i + 1];
        if (x - width < b[0]) b[0] = x - width;
        if (y - width < b[1]) b[1] = y - width;
        if (x + width > b[2]) b[2] = x + width;
        if (y + width > b[3]) b[3] = y + width;
    }
    fill(c, d_line, q, b, rgb, 0, 1);
}

/* ── Letters: lines on a grid 4 wide and 6 high, "xy" by "xy" ──────────── */

static const char *letter(char ch)
{
    switch (ch) {
    case 'A': return "062046 1434";
    case 'B': return "0333444536060030414233";
    case 'C': return "4130100105163645";
    case 'E': return "40000646 0333";
    case 'H': return "0006 4046 0343";
    case 'I': return "2026";
    case 'L': return "000646";
    case 'N': return "06004640";
    case 'O': return "103041453616050110";
    case 'P': return "06003041423303";
    case 'R': return "06003041423303 2346";
    case 'S': return "413010010213334445361605";
    case 'T': return "0040 2026";
    case 'X': return "0046 4006";
    case 'Y': return "002340 2326";
    case 'Z': return "00400646";
    case '1': return "112026";
    case '2': return "011030414206 0646";
    default:  return "";
    }
}

/* Centred on x, y; each letter w by h, `gap` between two. */
static void text(Canvas *c, const char *s, float x, float y, float w, float h, float gap, float width, uint32_t rgb)
{
    float at = x - (strlen(s) * (w + gap) - gap) / 2;
    for (; *s; s++, at += w + gap) {
        float pt[2 * 16];
        int n = 0;
        for (const char *p = letter(*s);; p++) {
            if (*p == ' ' || !*p) {
                line(c, pt, n, width, rgb);
                n = 0;
                if (!*p) break;
                continue;
            }
            pt[2 * n] = at + (*p++ - '0') * w / 4;
            pt[2 * n++ + 1] = y - h / 2 + (*p - '0') * h / 6;
        }
    }
}

/* ── Buttons ────────────────────────────────────────────────────────────── */

enum { SOUTH, EAST, WEST, NORTH };
#define DARK  0x34373E
#define EDGE  0x9AA0AA
#define WHITE 0xF4F6FA

static void face(Canvas *c, int style, int which, float x, float y, float r)
{
    float s = r / 11.5f, w = 2.1f * s;
    disc(c, x, y, r, EDGE, 0.35f);
    disc(c, x, y, r - 1.1f * s, DARK, 0.45f);
    if (style == NFL_ICONS_SWITCH) {
        static const char *const n[] = {"B", "A", "Y", "X"};
        text(c, n[which], x, y, 7.6f * s, 10.4f * s, 0, w * 1.05f, WHITE);
        return;
    }
    if (which == SOUTH) {
        float e = 4.6f * s;
        line(c, (float[]){x - e, y - e, x + e, y + e}, 2, w, 0x8DB4FF);
        line(c, (float[]){x + e, y - e, x - e, y + e}, 2, w, 0x8DB4FF);
    } else if (which == EAST) {
        fill(c, d_ring, (float[]){x, y, 5.4f * s, w / 2}, (float[]){x - r, y - r, x + r, y + r}, 0xFF7272, 0, 1);
    } else if (which == WEST) {
        float e = 4.6f * s;
        line(c, (float[]){x - e, y - e, x + e, y - e, x + e, y + e, x - e, y + e, x - e, y - e}, 5, w, 0xF5A0DC);
    } else {
        float e = 5.9f * s;
        line(c, (float[]){x, y - e, x + e * 0.93f, y + e * 0.6f, x - e * 0.93f, y + e * 0.6f, x, y - e}, 4, w, 0x5CE6BC);
    }
}

/* A shoulder button (rounder on top) or a trigger, with its name. */
static void shoulder(Canvas *c, int style, int right, int trigger, float x, float y, float w, float h)
{
    char n[3] = {right ? 'R' : 'L', 0, 0};
    float q[6] = {x - w / 2, y - h / 2, x + w / 2, y + h / 2, h * (trigger ? 0.42f : 0.36f), h * 0.16f};
    float in = h * 0.07f, lh = h * 0.5f, lw;
    if (in < 0.8f) in = 0.8f;
    if (style != NFL_ICONS_SWITCH)
        n[1] = trigger ? '2' : '1';
    else if (trigger)
        n[1] = n[0], n[0] = 'Z';
    fill(c, d_box, q, q, EDGE, 0.35f, h);
    q[0] += in; q[1] += in; q[2] -= in; q[3] -= in; q[4] -= in; q[5] -= in * 0.5f;
    fill(c, d_box, q, q, DARK, 0.5f, h);
    lw = n[1] ? w * 0.26f : w * 0.32f;
    if (lw > lh * 0.72f) lw = lh * 0.72f;
    text(c, n, x, y + h * 0.03f, lw, lh, w * 0.14f, lh * 0.2f, WHITE);
}

/* START / BACK, in a cell 32 by 27 whose top left corner is x, y: a word over a button on the game's sheet. */
static void middle(Canvas *c, int style, int start, float x, float y)
{
    float mx = x + 15.5f, my = y + 13;
    if (style == NFL_ICONS_SWITCH) {
        disc(c, mx, my, 10, EDGE, 0.35f);
        disc(c, mx, my, 8.9f, DARK, 0.45f);
        line(c, (float[]){mx - 4.8f, my, mx + 4.8f, my}, 2, 2.6f, WHITE);
        if (start)
            line(c, (float[]){mx, my - 4.8f, mx, my + 4.8f}, 2, 2.6f, WHITE);
        return;
    }
    {
        const int word = style != NFL_ICONS_PS5;
        const float by = word ? y + 18 : my, bh = word ? 5 : 8.5f;
        float q[6] = {mx - bh * 0.95f, by - bh, mx + bh * 0.95f, by + bh, bh * 0.9f, bh * 0.9f};
        fill(c, d_box, q, q, EDGE, 0.35f, bh);
        for (int i = 0; i < 6; i++) q[i] += i == 2 || i == 3 || i > 3 ? -1 : 1;
        fill(c, d_box, q, q, DARK, 0.45f, bh);
        if (word) {
            const char *n = style == NFL_ICONS_PS4 ? (start ? "OPTIONS" : "SHARE") : start ? "START" : "SELECT";
            const float len = (float)strlen(n), gap = 1.7f;
            float w = (29.5f - gap * (len - 1)) / len;
            if (w > 4.4f) w = 4.4f;
            text(c, n, mx, y + 6, w, 7, gap, 2.6f, 0x101216);     /* (dark round the letters, as the game's) */
            text(c, n, mx, y + 6, w, 7, gap, 1.25f, WHITE);
        } else if (start) {
            for (int i = -1; i <= 1; i++)
                line(c, (float[]){mx - 3.8f, my + i * 3.4f, mx + 3.8f, my + i * 3.4f}, 2, 1.5f, WHITE);
        } else {
            line(c, (float[]){mx, my + 2.6f, mx, my - 4.2f}, 2, 1.5f, WHITE);
            line(c, (float[]){mx - 3, my + 2.9f, mx - 4.6f, my - 1.8f}, 2, 1.5f, WHITE);
            line(c, (float[]){mx + 3, my + 2.9f, mx + 4.6f, my - 1.8f}, 2, 1.5f, WHITE);
        }
    }
}

/* ── The sheets ─────────────────────────────────────────────────────────── */

static const struct { uint64_t hash; uint32_t w, h; } s_sheets[PAD_SHEETS] = {
    {0x2EAD2E2E6DC93B86ull, 128, 128},
    {0xB2F0537C1B759ADBull, 128, 64},
    {0x3A6206A5728EB305ull, 64, 64},
    {0xE882B7A9FA566C3Aull, 128, 64},
};

int pad_icons_sheet(uint64_t hash, uint32_t w, uint32_t h)
{
    for (int i = 0; i < PAD_SHEETS; i++)
        if (s_sheets[i].hash == hash && s_sheets[i].w == w && s_sheets[i].h == h)
            return i + 1;
    return 0;
}

/* Between the texels, as the sampler does; colours by their alpha. */
static uint32_t between(const uint32_t *in, int w, int h, float x, float y)
{
    int x0 = (int)floorf(x), y0 = (int)floorf(y);
    float fx = x - x0, fy = y - y0, s[4] = {0};
    uint32_t v;
    for (int i = 0; i < 4; i++) {
        int tx = x0 + (i & 1), ty = y0 + (i >> 1);
        uint32_t t = in[(ty < 0 ? 0 : ty >= h ? h - 1 : ty) * w + (tx < 0 ? 0 : tx >= w ? w - 1 : tx)];
        float k = (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy), a = (t >> 24) * k;
        s[3] += a;
        for (int ch = 0; ch < 3; ch++) s[ch] += ((t >> 8 * ch) & 255) * a;
    }
    v = (uint32_t)(s[3] + 0.5f) << 24;
    for (int ch = 0; ch < 3 && s[3] > 0; ch++) v |= (uint32_t)(s[ch] / s[3] + 0.5f) << 8 * ch;
    return v;
}

static void clear(Canvas *c, int x0, int y0, int x1, int y1)
{
    for (int y = y0 * c->k; y < y1 * c->k; y++)
        memset(&c->px[y * c->w + x0 * c->k], 0, (size_t)(x1 - x0) * c->k * 4);
}

void pad_icons_draw(int sheet, int style, const uint32_t *in, int w, int h, int k, uint32_t *out)
{
    Canvas c = {out, w * k, h * k, k};
    uint32_t bare[64 * 64];
    if (sheet == 3 && style > NFL_ICONS_XBOX) {      /* the arrows without a button go under the ones with */
        for (int r = 0; r < 4; r++)
            memcpy(bare + 64 * 16 * r, in, 64 * 16 * 4);
        in = bare;
    }
    for (int y = 0; y < c.h; y++)
        for (int x = 0; x < c.w; x++)
            out[y * c.w + x] = between(in, w, h, (x + 0.5f) / k - 0.5f, (y + 0.5f) / k - 0.5f);
    if (style <= NFL_ICONS_XBOX)
        return;
    switch (sheet) {
    case 1:                         /* most text: A Y X B / START BACK (stick) (!) / L R White Black / ... */
        clear(&c, 0, 0, 128, 32);
        face(&c, style, SOUTH, 15.6f, 15.5f, 10.6f);
        face(&c, style, NORTH, 47.6f, 15.5f, 10.6f);
        face(&c, style, WEST, 79.5f, 15.5f, 10.6f);
        face(&c, style, EAST, 111.5f, 15.5f, 10.6f);
        clear(&c, 0, 37, 63, 64);
        middle(&c, style, 1, 0, 37);
        middle(&c, style, 0, 32.5f, 37);
        clear(&c, 0, 64, 128, 96);
        shoulder(&c, style, 0, 1, 16, 80, 18, 18);
        shoulder(&c, style, 1, 1, 48, 80, 18, 18);
        shoulder(&c, style, 0, 0, 80, 80.5f, 18, 14);
        shoulder(&c, style, 1, 0, 112, 80.5f, 18, 14);
        break;
    case 2:                         /* in the match: A B X Y / L (field markers) */
        clear(&c, 0, 0, 128, 32);
        face(&c, style, SOUTH, 14.5f, 17, 11.6f);
        face(&c, style, EAST, 48, 16.5f, 11.4f);
        face(&c, style, WEST, 80, 16.5f, 11.4f);
        face(&c, style, NORTH, 113, 16.5f, 11.4f);
        clear(&c, 4, 36, 28, 62);
        shoulder(&c, style, 0, 1, 16, 49, 18, 18);
        break;
    case 3:                         /* on arrows: none / L R / White Black / A Y */
        shoulder(&c, style, 0, 1, 23, 23.5f, 17, 15);
        shoulder(&c, style, 1, 1, 41, 23.5f, 17, 15);
        shoulder(&c, style, 0, 0, 23, 39.8f, 17, 12.5f);
        shoulder(&c, style, 1, 0, 41, 39.8f, 17, 12.5f);
        face(&c, style, SOUTH, 21, 55.8f, 7.9f);
        face(&c, style, NORTH, 43, 55.8f, 7.9f);
        break;
    case 4:                         /* first person football, training: A B X Y / L R (arrows) */
        clear(&c, 0, 0, 128, 32);
        face(&c, style, SOUTH, 15.5f, 15.5f, 13.5f);
        face(&c, style, EAST, 47.5f, 15.5f, 13.5f);
        face(&c, style, WEST, 79.5f, 15.5f, 13.5f);
        face(&c, style, NORTH, 111.5f, 15.5f, 13.5f);
        clear(&c, 0, 32, 64, 64);
        shoulder(&c, style, 0, 1, 16, 48, 29, 28);
        shoulder(&c, style, 1, 1, 48, 48, 29, 28);
        break;
    }
}
