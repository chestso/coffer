/*
 * coffer — clipboard reads (OSC 5522, read side).
 *
 * The host owns the clipboard data and the consent policy; coffer only
 * parses requests and formats replies. The feature is installed when all
 * four clipboard callbacks are present on the terminal.
 *
 * Requests are answered synchronously from the host callbacks: the parser
 * stalls for as long as a callback runs.
 */

#include "coffer_internal.h"

#include <string.h>

#define CFR_CLIP_MAX_CHUNK   4096
#define CFR_CLIP_META_MAX    1024
#define CFR_CLIP_PAYLOAD_MAX 8192
#define CFR_CLIP_FIELD_MAX   256
#define CFR_CLIP_MIMES_MAX   2048
#define CFR_CLIP_WORDS_MAX   16
#define CFR_CLIP_WORD_MAX    255
#define CFR_CLIP_ID_MAX      64

bool cfr_clipboard_installed(const CfrTerm *vt)
{
    return vt && vt->callbacks.clipboard_read_allowed &&
           vt->callbacks.clipboard_mimes && vt->callbacks.clipboard_data &&
           vt->callbacks.clipboard_free;
}

/* Strict RFC 4648 base64: the standard alphabet with required padding,
 * no whitespace, length a multiple of 4. `=` may only pad the final
 * quartet, at most two, and a one-'=' pad must be at position 4. */
static bool b64_alpha(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '+' || c == '/';
}

static bool b64_valid(const uint8_t *s, size_t len)
{
    if (len % 4 != 0)
        return false;
    for (size_t i = 0; i < len; i += 4) {
        bool last = (i + 4 == len);
        for (size_t j = 0; j < 4; j++) {
            uint8_t c = s[i + j];
            if (c == '=') {
                if (!last || j < 2)
                    return false;
                if (j == 2 && s[i + 3] != '=')
                    return false;
            } else if (!b64_alpha(c)) {
                return false;
            }
        }
    }
    return true;
}

/* Decode one base64 field into a NUL-terminated buffer of `cap` bytes.
 * Returns false when the base64 is invalid, the decoded value is too
 * long, or allocation fails. */
static bool decode_field(CfrTerm *vt, const uint8_t *raw, size_t raw_len,
                         char *out, size_t cap)
{
    if (!b64_valid(raw, raw_len))
        return false;
    size_t dlen = 0;
    uint8_t *d = cfr_base64_decode(vt, (const char *)raw, raw_len, &dlen);
    if (!d)
        return false;
    if (dlen > cap - 1) {
        cfr_dealloc(vt, d);
        return false;
    }
    memcpy(out, d, dlen);
    out[dlen] = '\0';
    cfr_dealloc(vt, d);
    return true;
}

/* Decoded payload: 1..2048 bytes of printable ASCII 0x21..0x7e and single
 * spaces, at most 16 words of at most 255 bytes each. */
static bool mimes_text_valid(const uint8_t *t, size_t len)
{
    if (len == 0 || len > CFR_CLIP_MIMES_MAX)
        return false;
    if (t[0] == ' ' || t[len - 1] == ' ')
        return false;
    size_t words = 1;
    size_t wlen = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t c = t[i];
        if (c == ' ') {
            if (wlen == 0)
                return false; /* double space */
            if (++words > CFR_CLIP_WORDS_MAX)
                return false;
            wlen = 0;
        } else {
            if (c < 0x21 || c > 0x7e)
                return false;
            if (++wlen > CFR_CLIP_WORD_MAX)
                return false;
        }
    }
    return true;
}

typedef struct
{
    const char *id; /* "" when absent */
    const char *pw; /* NULL when the request carried no pw */
} ReplyCtx;

/* Build and send one `ESC ] 5522 ; type=read:... ST` packet in a single
 * output write. Returns false on allocation failure (the packet is
 * dropped and the caller stops the reply; the app times out). */
static bool emit_packet(CfrTerm *vt, const ReplyCtx *c, const char *status,
                        const char *mime, const uint8_t *chunk, size_t n,
                        bool with_loc)
{
    static const char head[] = "\x1b]5522;type=read:status=";
    static const char loc[] = ":loc=primary";
    static const char st[] = "\x1b\\";
    char *mime_b64 = NULL;
    size_t mime_b64_len = 0;
    char *pw_b64 = NULL;
    size_t pw_b64_len = 0;
    char *chunk_b64 = NULL;
    size_t chunk_b64_len = 0;

    if (mime) {
        mime_b64 = cfr_base64_encode(vt, (const uint8_t *)mime, strlen(mime),
                                     &mime_b64_len);
        if (!mime_b64)
            goto fail;
    }
    if (c->pw) {
        pw_b64 = cfr_base64_encode(vt, (const uint8_t *)c->pw, strlen(c->pw),
                                   &pw_b64_len);
        if (!pw_b64)
            goto fail;
    }
    if (n > 0) {
        chunk_b64 = cfr_base64_encode(vt, chunk, n, &chunk_b64_len);
        if (!chunk_b64)
            goto fail;
    }

    size_t id_len = c->id ? strlen(c->id) : 0;
    size_t status_len = strlen(status);
    size_t total = sizeof(head) - 1 + status_len +
                   (with_loc ? sizeof(loc) - 1 : 0) + (id_len ? 4 + id_len : 0) +
                   (mime_b64 ? 6 + mime_b64_len : 0) +
                   (pw_b64 ? 4 + pw_b64_len : 0) +
                   (chunk_b64 ? 1 + chunk_b64_len : 0) + sizeof(st) - 1;
    char *buf = cfr_alloc(vt, total);
    if (!buf)
        goto fail;

    size_t p = 0;
    memcpy(buf + p, head, sizeof(head) - 1);
    p += sizeof(head) - 1;
    memcpy(buf + p, status, status_len);
    p += status_len;
    if (with_loc) {
        memcpy(buf + p, loc, sizeof(loc) - 1);
        p += sizeof(loc) - 1;
    }
    if (id_len) {
        memcpy(buf + p, ":id=", 4);
        p += 4;
        memcpy(buf + p, c->id, id_len);
        p += id_len;
    }
    if (mime_b64) {
        memcpy(buf + p, ":mime=", 6);
        p += 6;
        memcpy(buf + p, mime_b64, mime_b64_len);
        p += mime_b64_len;
    }
    if (pw_b64) {
        memcpy(buf + p, ":pw=", 4);
        p += 4;
        memcpy(buf + p, pw_b64, pw_b64_len);
        p += pw_b64_len;
    }
    if (chunk_b64) {
        buf[p++] = ';';
        memcpy(buf + p, chunk_b64, chunk_b64_len);
        p += chunk_b64_len;
    }
    memcpy(buf + p, st, sizeof(st) - 1);
    p += sizeof(st) - 1;
    cfr_emit_bytes(vt, (const uint8_t *)buf, p);

    cfr_dealloc(vt, buf);
    cfr_dealloc(vt, mime_b64);
    cfr_dealloc(vt, pw_b64);
    cfr_dealloc(vt, chunk_b64);
    return true;

fail:
    cfr_dealloc(vt, mime_b64);
    cfr_dealloc(vt, pw_b64);
    cfr_dealloc(vt, chunk_b64);
    return false;
}

/* Emit a type's bytes as DATA packets of at most CFR_CLIP_MAX_CHUNK raw
 * bytes. A zero-length type emits no DATA at all. */
static bool emit_data_chunks(CfrTerm *vt, const ReplyCtx *ctx, const char *mime,
                             const uint8_t *data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > CFR_CLIP_MAX_CHUNK)
            n = CFR_CLIP_MAX_CHUNK;
        if (!emit_packet(vt, ctx, "DATA", mime, data + off, n, false))
            return false;
        off += n;
    }
    return true;
}

static bool key_is(const uint8_t *k, size_t klen, const char *name)
{
    size_t nlen = strlen(name);
    return klen == nlen && memcmp(k, name, nlen) == 0;
}

/* OSC 5522 dispatcher. Returns true when the body was ours (answered or
 * ignored); false leaves it to the generic `osc` callback (another type,
 * or the feature is not installed). */
bool cfr_clipboard_osc(CfrTerm *vt, const uint8_t *body, size_t len)
{
    if (!cfr_clipboard_installed(vt))
        return false;

    /* The body is `metadata ; payload`. */
    size_t sep = 0;
    while (sep < len && body[sep] != ';')
        sep++;
    size_t meta_len = sep;
    const uint8_t *payload = NULL;
    size_t payload_len = 0;
    if (sep < len) {
        payload = body + sep + 1;
        payload_len = len - sep - 1;
    }
    if (meta_len > CFR_CLIP_META_MAX || payload_len > CFR_CLIP_PAYLOAD_MAX)
        return true;

    const uint8_t *type_v = NULL, *id_v = NULL, *loc_v = NULL, *pw_v = NULL,
                  *name_v = NULL;
    size_t type_len = 0, id_len = 0, loc_len = 0, pw_len = 0, name_len = 0;

    size_t pos = 0;
    for (;;) {
        size_t start = pos;
        while (pos < meta_len && body[pos] != ':')
            pos++;
        size_t tlen = pos - start;
        const uint8_t *tok = body + start;
        const uint8_t *eq = NULL;
        for (size_t i = 0; i < tlen; i++) {
            if (tok[i] == '=') {
                eq = tok + i;
                break;
            }
        }
        if (eq) {
            size_t klen = (size_t)(eq - tok);
            const uint8_t *val = eq + 1;
            size_t vlen = tlen - klen - 1;
            if (key_is(tok, klen, "type")) {
                type_v = val;
                type_len = vlen;
            } else if (key_is(tok, klen, "id")) {
                id_v = val;
                id_len = vlen;
            } else if (key_is(tok, klen, "loc")) {
                loc_v = val;
                loc_len = vlen;
            } else if (key_is(tok, klen, "pw")) {
                pw_v = val;
                pw_len = vlen;
            } else if (key_is(tok, klen, "name")) {
                name_v = val;
                name_len = vlen;
            }
        }
        if (pos >= meta_len)
            break;
        pos++; /* skip ':' */
    }

    if (!type_v || type_len != 4 || memcmp(type_v, "read", 4) != 0)
        return false;

    char idbuf[CFR_CLIP_ID_MAX + 1];
    size_t idn = 0;
    if (id_v) {
        for (size_t i = 0; i < id_len && idn < CFR_CLIP_ID_MAX; i++) {
            uint8_t c = id_v[i];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '+' ||
                c == '.')
                idbuf[idn++] = (char)c;
        }
    }
    idbuf[idn] = '\0';

    bool primary = false;
    if (loc_v && loc_len == 7 && memcmp(loc_v, "primary", 7) == 0)
        primary = true;

    char pwbuf[CFR_CLIP_FIELD_MAX + 1] = { 0 };
    const char *pw = NULL;
    if (pw_v) {
        if (!decode_field(vt, pw_v, pw_len, pwbuf, sizeof(pwbuf)))
            return true; /* invalid base64: the request is ignored */
        pw = pwbuf;
    }

    char namebuf[CFR_CLIP_FIELD_MAX + 1] = { 0 };
    const char *name = "";
    if (name_v) {
        if (!decode_field(vt, name_v, name_len, namebuf, sizeof(namebuf)))
            return true;
        name = namebuf;
    }

    /* An empty payload is invalid for a read: ignored, no reply. */
    if (!payload || payload_len == 0)
        return true;
    if (!b64_valid(payload, payload_len))
        return true;

    size_t declen = 0;
    uint8_t *dec =
        cfr_base64_decode(vt, (const char *)payload, payload_len, &declen);
    if (!dec)
        return true;
    if (declen == 0 || !mimes_text_valid(dec, declen)) {
        cfr_dealloc(vt, dec);
        return true;
    }
    bool list_only = declen == 1 && dec[0] == '.';
    char *mimes_buf = cfr_alloc(vt, declen + 1);
    if (!mimes_buf) {
        cfr_dealloc(vt, dec);
        return true;
    }
    memcpy(mimes_buf, dec, declen);
    mimes_buf[declen] = '\0';
    cfr_dealloc(vt, dec);

    CfrClipboardRead req;
    req.primary = primary;
    req.list_only = list_only;
    req.id = idbuf;
    req.password = pw ? pw : "";
    req.name = name;
    req.mimes = list_only ? "" : mimes_buf;

    ReplyCtx ctx;
    ctx.id = idbuf;
    ctx.pw = pw;

    if (!vt->callbacks.clipboard_read_allowed(&req, vt->callback_user)) {
        emit_packet(vt, &ctx, "EPERM", NULL, NULL, 0, false);
        cfr_dealloc(vt, mimes_buf);
        return true;
    }

    char *s = vt->callbacks.clipboard_mimes(primary, vt->callback_user);
    if (!s) {
        emit_packet(vt, &ctx, "ENOSYS", NULL, NULL, 0, false);
        cfr_dealloc(vt, mimes_buf);
        return true;
    }

    bool complete = emit_packet(vt, &ctx, "OK", NULL, NULL, 0, primary);
    if (complete) {
        if (list_only) {
            if (s[0] == '\0') {
                complete = emit_packet(vt, &ctx, "DATA", ".", NULL, 0, false);
            } else {
                size_t slen = strlen(s);
                char *list = cfr_alloc(vt, slen + 2);
                if (!list) {
                    complete = false;
                } else {
                    memcpy(list, s, slen);
                    list[slen] = '\n';
                    complete = emit_data_chunks(vt, &ctx, ".",
                                                (const uint8_t *)list, slen + 1);
                    cfr_dealloc(vt, list);
                }
            }
        } else {
            size_t i = 0;
            while (mimes_buf[i] != '\0' && complete) {
                size_t wstart = i;
                while (mimes_buf[i] != '\0' && mimes_buf[i] != ' ')
                    i++;
                size_t wlen = i - wstart;
                char word[CFR_CLIP_WORD_MAX + 1];
                memcpy(word, mimes_buf + wstart, wlen);
                word[wlen] = '\0';
                size_t n = 0;
                void *d = vt->callbacks.clipboard_data(
                    word, primary, &n, vt->callback_user);
                if (d) {
                    complete = emit_data_chunks(vt, &ctx, word,
                                                (const uint8_t *)d, n);
                    vt->callbacks.clipboard_free(d, vt->callback_user);
                }
                if (mimes_buf[i] == ' ')
                    i++;
            }
        }
    }
    if (complete)
        emit_packet(vt, &ctx, "DONE", NULL, NULL, 0, false);
    vt->callbacks.clipboard_free(s, vt->callback_user);
    cfr_dealloc(vt, mimes_buf);
    return true;
}

bool cfr_clipboard_paste_event(CfrTerm *vt, bool primary, const char *password)
{
    if (!vt || !cfr_clipboard_installed(vt) ||
        !vt->modes[CFR_MODE_CLIPBOARD_EVENTS])
        return false;
    if (!password || password[0] == '\0')
        return false;
    char *mimes = vt->callbacks.clipboard_mimes(primary, vt->callback_user);
    if (!mimes)
        return false;

    ReplyCtx ctx;
    ctx.id = "";
    ctx.pw = password;

    bool complete = emit_packet(vt, &ctx, "OK", NULL, NULL, 0, primary);
    if (complete) {
        if (mimes[0] == '\0') {
            complete = emit_packet(vt, &ctx, "DATA", ".", NULL, 0, false);
        } else {
            size_t slen = strlen(mimes);
            char *list = cfr_alloc(vt, slen + 2);
            if (!list) {
                complete = false;
            } else {
                memcpy(list, mimes, slen);
                list[slen] = '\n';
                complete = emit_data_chunks(vt, &ctx, ".",
                                            (const uint8_t *)list, slen + 1);
                cfr_dealloc(vt, list);
            }
        }
    }
    if (complete)
        emit_packet(vt, &ctx, "DONE", NULL, NULL, 0, false);
    vt->callbacks.clipboard_free(mimes, vt->callback_user);
    return true;
}
