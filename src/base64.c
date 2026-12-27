/*
 * coffer — RFC 4648 base64 decoder and shared byte-buffer helpers.
 *
 * The decoder is shared by the kitty graphics (graphics.c), iTerm2
 * inline image (osc_1337.c) and Lottie (lottie.c) handlers. Whitespace
 * is stripped before decoding so payloads can be line-wrapped by the
 * client. cfr_buf_append backs the chunked-upload accumulators used by
 * the iTerm2 and Lottie handlers.
 *
 * Everything goes through the terminal's allocator, so a custom
 * CfrAllocator sees the same traffic the rest of the engine does.
 */

#include "coffer_internal.h"

#include <string.h>

/* Append n bytes to a growing buffer, doubling capacity as needed. One
 * byte is always kept past the appended data and set to '\0', so a
 * caller can treat the accumulator as a C string without reserving the
 * terminator itself (the payload is still counted in *len, which is
 * what cfr_base64_decode is given). Returns 0 on success, -1 on
 * allocation failure. */
int cfr_buf_append(CfrTerm *vt, uint8_t **buf, size_t *len, size_t *cap,
                   const void *data, size_t n)
{
    /* Zero-byte append is a no-op. Callers may pass a NULL buffer with
     * n=0 (kitty control-only chunks carry no payload at all); growing
     * the buffer would leave it NULL and the memcpy below would be UB
     * with a NULL destination. */
    if (n == 0)
        return 0;
    if (*len + n + 1 > *cap) {
        size_t ncap = *cap ? *cap : 256;
        while (ncap < *len + n + 1)
            ncap *= 2;
        uint8_t *nb = cfr_realloc(vt, *buf, ncap);
        if (!nb)
            return -1;
        *buf = nb;
        *cap = ncap;
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    (*buf)[*len] = '\0';
    return 0;
}

char *cfr_base64_encode(CfrTerm *vt, const uint8_t *in, size_t in_len,
                        size_t *out_len)
{
    static const char chars[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t cap = ((in_len + 2) / 3) * 4 + 1;
    char *out = cfr_alloc(vt, cap);
    if (!out)
        return NULL;
    size_t n = 0;
    for (size_t i = 0; i < in_len; i += 3) {
        uint32_t a = in[i];
        uint32_t b = i + 1 < in_len ? in[i + 1] : 0;
        uint32_t c = i + 2 < in_len ? in[i + 2] : 0;
        uint32_t triple = (a << 16) | (b << 8) | c;
        out[n++] = chars[(triple >> 18) & 0x3f];
        out[n++] = chars[(triple >> 12) & 0x3f];
        out[n++] = i + 1 < in_len ? chars[(triple >> 6) & 0x3f] : '=';
        out[n++] = i + 2 < in_len ? chars[triple & 0x3f] : '=';
    }
    out[n] = '\0';
    if (out_len)
        *out_len = n;
    return out;
}

/* 0..63 for the Base64 alphabet, 0xff for everything else (including '=',
 * which the slow path handles explicitly). */
/* clang-format off */
static const uint8_t b64_table[256] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x3e, 0xff, 0xff, 0xff, 0x3f,
    0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e,
    0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f, 0x30, 0x31, 0x32, 0x33, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
};
/* clang-format on */

void cfr_base64_dec_init(CfrBase64Dec *st)
{
    if (!st)
        return;
    memset(st, 0, sizeof(*st));
}

size_t cfr_base64_dec_bound(const CfrBase64Dec *st, size_t n)
{
    if (!st || st->failed)
        return 0;
    return ((size_t)st->held_n + n) / 4u * 3u;
}

static bool b64_decode_group(const uint8_t held[4], uint8_t *out, size_t *written)
{
    uint8_t v1 = b64_table[held[0]];
    uint8_t v2 = b64_table[held[1]];
    uint8_t v3 = held[2] == '=' ? 0u : b64_table[held[2]];
    uint8_t v4 = held[3] == '=' ? 0u : b64_table[held[3]];
    if (v1 >= 64u || v2 >= 64u ||
        (held[2] != '=' && v3 >= 64u) ||
        (held[3] != '=' && v4 >= 64u))
        return false;
    size_t n = 0;
    out[n++] = (uint8_t)((v1 << 2) | (v2 >> 4));
    if (held[2] != '=')
        out[n++] = (uint8_t)((v2 << 4) | (v3 >> 2));
    if (held[3] != '=')
        out[n++] = (uint8_t)((v3 << 6) | v4);
    *written = n;
    return true;
}

size_t cfr_base64_dec_feed(CfrBase64Dec *st, const uint8_t *in, size_t n,
                           uint8_t *out)
{
    if (!st || st->failed || !in)
        return 0;
    size_t i = 0, o = 0;
    while (i < n && !st->failed) {
        if (st->held_n == 0 && n - i >= 4) {
            uint8_t v1 = b64_table[in[i]];
            uint8_t v2 = b64_table[in[i + 1]];
            uint8_t v3 = b64_table[in[i + 2]];
            uint8_t v4 = b64_table[in[i + 3]];
            if ((v1 | v2 | v3 | v4) < 64u) {
                if (!out) {
                    st->failed = true;
                    break;
                }
                out[o++] = (uint8_t)((v1 << 2) | (v2 >> 4));
                out[o++] = (uint8_t)((v2 << 4) | (v3 >> 2));
                out[o++] = (uint8_t)((v3 << 6) | v4);
                i += 4;
                continue;
            }
        }
        uint8_t c = in[i++];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            continue;
        st->held[st->held_n++] = c;
        if (st->held_n == 4) {
            if (!out) {
                st->failed = true;
                break;
            }
            size_t w = 0;
            if (!b64_decode_group(st->held, out + o, &w)) {
                st->failed = true;
                break;
            }
            o += w;
            st->held_n = 0;
        }
    }
    return o;
}

uint8_t *cfr_base64_decode(CfrTerm *vt, const char *in, size_t in_len,
                           size_t *out_len)
{
    size_t cap = (in_len / 4) * 3 + 3;
    uint8_t *out = cfr_alloc(vt, cap);
    if (!out)
        return NULL;
    CfrBase64Dec dec;
    cfr_base64_dec_init(&dec);
    size_t written = cfr_base64_dec_feed(
        &dec, (const uint8_t *)in, in_len, out);
    if (dec.failed) {
        cfr_dealloc(vt, out);
        return NULL;
    }
    *out_len = written;
    return out;
}
