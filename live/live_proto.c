/* See live_proto.h. */
#include <string.h>
#include "live_proto.h"

/* ---- SHA-256 (FIPS 180-4), HMAC (RFC 2104) ---- */

typedef struct { uint32_t h[8]; uint64_t bytes; uint8_t b[64]; } Sha;

static uint32_t ror(uint32_t v, int n) { return v >> n | v << (32 - n); }

static void sha_block(uint32_t h[8], const uint8_t *p)
{
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
        0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
        0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
        0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64], s[8], i;
    for (i = 0; i < 16; ++i) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (; i < 64; ++i)
        w[i] = w[i - 16] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] + (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10);
    memcpy(s, h, sizeof s);
    for (i = 0; i < 64; ++i) {
        const uint32_t t = s[7] + (ror(s[4], 6) ^ ror(s[4], 11) ^ ror(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
        const uint32_t u = (ror(s[0], 2) ^ ror(s[0], 13) ^ ror(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove(s + 1, s, 7 * sizeof *s);
        s[4] += t;
        s[0] = t + u;
    }
    for (i = 0; i < 8; ++i) h[i] += s[i];
}

static void sha_start(Sha *s)
{
    static const uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, h, sizeof h);
    s->bytes = 0;
}
static void sha_add(Sha *s, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    while (n--) {
        s->b[s->bytes++ % 64] = *p++;
        if (s->bytes % 64 == 0) sha_block(s->h, s->b);
    }
}
static void sha_end(Sha *s, uint8_t out[32])
{
    const uint64_t bits = s->bytes * 8;
    static const uint8_t one = 0x80, none = 0;
    int i;
    sha_add(s, &one, 1);
    while (s->bytes % 64 != 56) sha_add(s, &none, 1);
    for (i = 7; i >= 0; --i) { const uint8_t b = (uint8_t)(bits >> 8 * i); sha_add(s, &b, 1); }
    for (i = 0; i < 32; ++i) out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}

void lv_sha256(const void *data, size_t bytes, uint8_t out[32])
{
    Sha s;
    sha_start(&s);
    sha_add(&s, data, bytes);
    sha_end(&s, out);
}

/* two pieces, to save copying */
static void hmac2(const uint8_t *key, size_t key_bytes, const void *a, size_t an, const void *b, size_t bn, uint8_t out[32])
{
    uint8_t pad[64], k[64], inner[32];
    Sha s;
    int i;
    memset(k, 0, sizeof k);
    if (key_bytes > 64) lv_sha256(key, key_bytes, k);
    else memcpy(k, key, key_bytes);
    for (i = 0; i < 64; ++i) pad[i] = k[i] ^ 0x36;
    sha_start(&s);
    sha_add(&s, pad, 64);
    sha_add(&s, a, an);
    if (bn) sha_add(&s, b, bn);
    sha_end(&s, inner);
    for (i = 0; i < 64; ++i) pad[i] = k[i] ^ 0x5C;
    sha_start(&s);
    sha_add(&s, pad, 64);
    sha_add(&s, inner, 32);
    sha_end(&s, out);
}
void lv_hmac(const uint8_t *key, size_t key_bytes, const void *data, size_t bytes, uint8_t out[32]) { hmac2(key, key_bytes, data, bytes, NULL, 0, out); }

int lv_same(const void *a, const void *b, size_t bytes)
{
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    uint8_t d = 0;
    while (bytes--) d |= *x++ ^ *y++;
    return !d;
}

void lv_verifier(const uint8_t secret[32], const uint8_t server[16], uint8_t out[32]) { lv_hmac(secret, 32, server, 16, out); }

void lv_prove(const uint8_t verifier[32], const uint8_t nonce[16], const uint8_t cookie[16], int proof, uint8_t out[32])
{
    uint8_t b[33];
    b[0] = proof ? 'P' : 'K';
    memcpy(b + 1, nonce, 16);
    memcpy(b + 17, cookie, 16);
    lv_hmac(verifier, 32, b, sizeof b, out);
}

void lv_who(const uint8_t verifier[32], uint8_t out[16])
{
    uint8_t h[32];
    lv_hmac(verifier, 32, "who", 3, h);
    memcpy(out, h, 16);
}

void lv_code_verifier(const uint8_t seed[32], const uint8_t verifier[32], const uint8_t server[16], const char host[64], char out[65])
{
    static const char d[] = "0123456789abcdef";
    uint8_t b[112], h[32];
    int i;
    memcpy(b, verifier, 32);
    memcpy(b + 32, server, 16);
    memcpy(b + 48, host, 64);
    lv_hmac(seed, 32, b, sizeof b, h);
    for (i = 0; i < 32; ++i) { out[2 * i] = d[h[i] >> 4]; out[2 * i + 1] = d[h[i] & 15]; }
    out[64] = 0;
}

/* ---- the messages ---- */

/* `from_server` is part of it, so that a packet cannot be sent back to where it came from. */
static void mac(const LvPipe *p, int from_server, const uint8_t *packet, int bytes, uint8_t out[LV_MAC])
{
    const uint8_t side = (uint8_t)from_server;
    uint8_t h[32];
    hmac2(p->key, 32, &side, 1, packet, bytes, h);
    memcpy(out, h, LV_MAC);
}

int lv_seal(LvPipe *p, uint8_t *packet, int kind, uint32_t seq, const void *body, int bytes)
{
    LvHead h;
    h.magic = LV_MAGIC;
    h.id = p->id;
    h.count = ++p->count;
    h.seq = seq;
    h.ack = p->got;
    h.kind = (uint8_t)kind;
    memcpy(packet, &h, sizeof h);
    if (bytes) memcpy(packet + sizeof h, body, bytes);
    mac(p, p->server, packet, (int)sizeof h + bytes, packet + sizeof h + bytes);
    return (int)sizeof h + bytes + LV_MAC;
}

void lv_pipe_open(LvPipe *p, uint32_t id, const uint8_t key[32], int server, uint64_t now)
{
    memset(p, 0, sizeof *p);
    p->id = id;
    memcpy(p->key, key, 32);
    p->server = (uint8_t)server;
    p->first = p->next = 1;
    p->heard = p->said = now;
    p->ping = -1;
}

int lv_pipe_take(LvPipe *p, const uint8_t *packet, int bytes, uint64_t now, int *kind, const uint8_t **body, int *body_bytes, int *fresh)
{
    LvHead h;
    uint8_t m[LV_MAC];
    const int n = bytes - (int)sizeof h - LV_MAC;
    if (n < 0) return 0;
    memcpy(&h, packet, sizeof h);
    if (n > (h.kind == LV_PEER || h.kind == LV_PEERED ? LV_PEER_ROOM : LV_BODY)) return 0;
    if (h.magic != LV_MAGIC || h.id != p->id) return 0;
    mac(p, !p->server, packet, bytes - LV_MAC, m);
    if (!lv_same(m, packet + bytes - LV_MAC, LV_MAC)) return 0;
    *fresh = h.count > p->seen;
    if (*fresh) { p->seen = h.count; p->heard = now; }
    if (h.kind == LV_BYE) return *fresh ? 3 : 1;
    while (p->first != p->next && (int32_t)(h.ack - p->first) >= 0) {
        const LvItem *i = &p->q[p->first % LV_WINDOW];
        if (i->times == 1 && h.ack == p->first) {                   /* (sent once: this answers that) */
            const int trip = (int)(now - i->sent_at);
            p->ping = p->ping < 0 ? trip : (p->ping * 3 + trip) / 4;
        }
        ++p->first;
    }
    if (!h.seq) {
        if (h.kind != LV_PEER && h.kind != LV_PEERED) return 1;
        *kind = h.kind;
        *body = packet + sizeof h;
        *body_bytes = n;
        return 4;
    }
    p->owe = 1;
    if (h.seq != p->got + 1) return 1;                              /* again, or one is missing: it will come */
    p->got = h.seq;
    *kind = h.kind;
    *body = packet + sizeof h;
    *body_bytes = n;
    return 2;
}

int lv_pipe_put(LvPipe *p, int kind, const void *body, int bytes)
{
    LvItem *i;
    if (p->next - p->first >= LV_WINDOW || bytes < 0 || bytes > LV_BODY) return 0;
    i = &p->q[p->next++ % LV_WINDOW];
    i->kind = (uint8_t)kind;
    i->bytes = (uint16_t)bytes;
    i->times = 0;
    if (bytes) memcpy(i->body, body, bytes);
    return 1;
}

void lv_pipe_run(LvPipe *p, uint64_t now, int alive, LvOut out, void *to)
{
    uint8_t packet[sizeof(LvHead) + LV_BODY + LV_MAC];
    const uint64_t again = p->ping < 0 ? 300 : p->ping * 2 + 60;
    uint32_t s;
    int sent = 0;
    for (s = p->first; s != p->next && s - p->first < 16; ++s) {    /* not everything at once */
        LvItem *i = &p->q[s % LV_WINDOW];
        if (i->times && now - i->sent_at < (again << (i->times < 4 ? i->times - 1 : 3))) continue;
        i->sent_at = now;
        if (i->times < 200) ++i->times;
        out(to, packet, lv_seal(p, packet, i->kind, s, i->body, i->bytes));
        sent = 1;
    }
    if (!sent && (p->owe || now - p->said >= (uint64_t)alive)) {
        out(to, packet, lv_seal(p, packet, LV_ACK, 0, NULL, 0));
        sent = 1;
    }
    if (sent) { p->owe = 0; p->said = now; }
}

void lv_pipe_bye(LvPipe *p, LvOut out, void *to)
{
    uint8_t packet[sizeof(LvHead) + LV_MAC];
    int i;
    for (i = 0; i < 3; ++i) out(to, packet, lv_seal(p, packet, LV_BYE, 0, NULL, 0));
}
