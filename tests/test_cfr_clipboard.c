/*
 * test_cfr_clipboard — kitty clipboard protocol (OSC 5522), read side.
 *
 * Covers the DECSET ?5522 paste-event mode and its DECRQM answer, the
 * read request parser (metadata, strict base64, MIME word rules), the
 * reply packets (OK / DATA / DONE / EPERM / ENOSYS), chunking, the
 * paste event, the generic-osc fall-through, and the recovery resets
 * (cfr_reset_input_state and RIS).
 */

#include "test_helpers.h"

#include <coffer/coffer.h>
#include <stdlib.h>
#include <string.h>

#define OUT_CAP   131072
#define IMAGE_LEN 10000

typedef struct
{
    char out[OUT_CAP];
    size_t out_len;
    int out_calls;

    int set_mode_calls;
    int clip_mode_calls;
    bool last_clip_on;

    int osc_calls;
    int osc_code;
    char osc_body[512];
    size_t osc_body_len;

    bool allowed_ok;
    int allowed_calls;
    bool last_primary;
    bool last_list_only;
    char last_id[128];
    char last_pw[512];
    char last_name[512];
    char last_mimes[2200];

    int mimes_calls;
    bool mimes_null;
    bool mimes_empty;
    int data_calls;
    int free_calls;
    int outstanding;

    /* text/plain payload override (NULL text_buf + text_custom false
     * serves "hello"). */
    bool text_custom;
    const uint8_t *text_buf;
    size_t text_len;
} Host;

static void cb_output(const uint8_t *bytes, size_t len, void *user)
{
    Host *h = user;
    h->out_calls++;
    size_t room = sizeof(h->out) - h->out_len - 1;
    if (len > room)
        len = room;
    memcpy(h->out + h->out_len, bytes, len);
    h->out_len += len;
    h->out[h->out_len] = '\0';
}

static void cb_set_mode(CfrMode mode, bool on, void *user)
{
    Host *h = user;
    h->set_mode_calls++;
    if (mode == CFR_MODE_CLIPBOARD_EVENTS) {
        h->clip_mode_calls++;
        h->last_clip_on = on;
    }
}

static void cb_osc(int code, const char *data, size_t len, void *user)
{
    Host *h = user;
    h->osc_calls++;
    h->osc_code = code;
    h->osc_body_len = len < sizeof(h->osc_body) - 1 ? len
                                                    : sizeof(h->osc_body) - 1;
    memcpy(h->osc_body, data, h->osc_body_len);
    h->osc_body[h->osc_body_len] = '\0';
}

static bool cb_allowed(const CfrClipboardRead *req, void *user)
{
    Host *h = user;
    h->allowed_calls++;
    h->last_primary = req->primary;
    h->last_list_only = req->list_only;
    snprintf(h->last_id, sizeof(h->last_id), "%s", req->id);
    snprintf(h->last_pw, sizeof(h->last_pw), "%s", req->password);
    snprintf(h->last_name, sizeof(h->last_name), "%s", req->name);
    snprintf(h->last_mimes, sizeof(h->last_mimes), "%s", req->mimes);
    return h->allowed_ok;
}

static char *cb_mimes(bool primary, void *user)
{
    (void)primary;
    Host *h = user;
    h->mimes_calls++;
    if (h->mimes_null)
        return NULL;
    if (h->mimes_empty) {
        char *s = malloc(1);
        if (s)
            s[0] = '\0';
        h->outstanding++;
        return s;
    }
    char *s = malloc(sizeof("image/png text/plain"));
    if (!s)
        return NULL;
    memcpy(s, "image/png text/plain", sizeof("image/png text/plain"));
    h->outstanding++;
    return s;
}

static void *cb_data(const char *mime, bool primary, size_t *len, void *user)
{
    (void)primary;
    Host *h = user;
    h->data_calls++;
    if (strcmp(mime, "image/png") == 0) {
        uint8_t *buf = malloc(IMAGE_LEN);
        if (!buf)
            return NULL;
        for (size_t i = 0; i < IMAGE_LEN; i++)
            buf[i] = (uint8_t)(i & 0xffu);
        *len = IMAGE_LEN;
        h->outstanding++;
        return buf;
    }
    if (strcmp(mime, "text/plain") == 0) {
        size_t n = h->text_custom ? h->text_len : 5;
        uint8_t *buf = malloc(n > 0 ? n : 1);
        if (!buf)
            return NULL;
        if (n > 0) {
            if (h->text_custom)
                memcpy(buf, h->text_buf, n);
            else
                memcpy(buf, "hello", 5);
        }
        *len = n;
        h->outstanding++;
        return buf;
    }
    return NULL;
}

static void cb_free(void *p, void *user)
{
    Host *h = user;
    h->free_calls++;
    h->outstanding--;
    free(p);
}

/* n_callbacks = 4 installs the feature; anything less leaves it out. */
static CfrTerm *make_term(Host *h, int n_callbacks)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = 4;
    cfg.cols = 10;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    CfrTerm *vt = cfr_new(&cfg);

    CfrCallbacks cb = { 0 };
    cb.output = cb_output;
    cb.set_mode = cb_set_mode;
    cb.osc = cb_osc;
    if (n_callbacks >= 1)
        cb.clipboard_read_allowed = cb_allowed;
    if (n_callbacks >= 2)
        cb.clipboard_mimes = cb_mimes;
    if (n_callbacks >= 3)
        cb.clipboard_data = cb_data;
    if (n_callbacks >= 4)
        cb.clipboard_free = cb_free;
    cfr_set_callbacks(vt, &cb, h);
    return vt;
}

static void feed_n(CfrTerm *vt, const char *s, size_t n)
{
    cfr_input_write(vt, (const uint8_t *)s, n);
}

static void feed(CfrTerm *vt, const char *s)
{
    feed_n(vt, s, strlen(s));
}

static void reset_output(Host *h)
{
    h->out_len = 0;
    h->out[0] = '\0';
    h->out_calls = 0;
}

static void reset_host_calls(Host *h)
{
    reset_output(h);
    h->allowed_calls = 0;
    h->mimes_calls = 0;
    h->data_calls = 0;
    h->free_calls = 0;
}

typedef struct
{
    const char *p;
    size_t len;
} Packet;

/* Walk the captured output packet by packet; each packet is the bytes
 * between `ESC ]` and the `ESC \` terminator (the terminator is not part
 * of p/len). */
static bool next_packet(const char *out, size_t out_len, size_t *pos,
                        Packet *pkt)
{
    if (*pos >= out_len)
        return false;
    size_t start = *pos;
    size_t i = start;
    while (i + 1 < out_len) {
        if ((uint8_t)out[i] == 0x1b && out[i + 1] == '\\')
            break;
        i++;
    }
    if (i + 1 >= out_len)
        return false;
    pkt->p = out + start;
    pkt->len = i - start;
    *pos = i + 2;
    return true;
}

static bool pkt_eq(Packet pkt, const char *expected)
{
    size_t elen = strlen(expected);
    return pkt.len == elen && memcmp(pkt.p, expected, elen) == 0;
}

static bool pkt_has(Packet pkt, const char *needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0 || pkt.len < nlen)
        return false;
    for (size_t i = 0; i + nlen <= pkt.len; i++)
        if (memcmp(pkt.p + i, needle, nlen) == 0)
            return true;
    return false;
}

/* The payload of a DATA packet: after the second ';' (the first ends the
 * `5522` code). */
static bool data_payload(Packet pkt, const char **out, size_t *out_len)
{
    const char *semi1 = memchr(pkt.p, ';', pkt.len);
    if (!semi1)
        return false;
    size_t off = (size_t)(semi1 - pkt.p) + 1;
    const char *semi2 = memchr(pkt.p + off, ';', pkt.len - off);
    if (!semi2)
        return false;
    *out = semi2 + 1;
    *out_len = pkt.len - ((size_t)(semi2 - pkt.p) + 1);
    return true;
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

static size_t b64_decode(const char *in, size_t in_len, uint8_t *out,
                         size_t cap)
{
    size_t n = 0;
    for (size_t i = 0; i + 3 < in_len; i += 4) {
        int a = b64_val(in[i]);
        int b = b64_val(in[i + 1]);
        int c = in[i + 2] == '=' ? 0 : b64_val(in[i + 2]);
        int d = in[i + 3] == '=' ? 0 : b64_val(in[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0)
            break;
        if (n < cap)
            out[n++] = (uint8_t)((a << 2) | (b >> 4));
        if (in[i + 2] != '=' && n < cap)
            out[n++] = (uint8_t)(((b & 0xf) << 4) | (c >> 2));
        if (in[i + 3] != '=' && n < cap)
            out[n++] = (uint8_t)(((c & 0x3) << 6) | d);
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* C1: mode, DECRQM, recovery resets                                   */
/* ------------------------------------------------------------------ */

/* Without the four callbacks the mode does not exist: DECRQM answers 0 and
 * DECSET is ignored without a set_mode report. */
static void test_not_installed(void)
{
    Host h = { 0 };
    CfrTerm *vt = make_term(&h, 0);

    feed(vt, "\x1b[?5522$p");
    ASSERT_STR_EQ(h.out, "\x1b[?5522;0$y");

    reset_output(&h);
    feed(vt, "\x1b[?5522h");
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(h.set_mode_calls, 0);
    ASSERT_STR_EQ(h.out, "");

    feed(vt, "\x1b[?5522l");
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(h.set_mode_calls, 0);
    cfr_free(vt);
}

/* A partial set of callbacks is not installed either. */
static void test_partial_callbacks_not_installed(void)
{
    for (int n = 1; n < 4; n++) {
        Host h = { 0 };
        CfrTerm *vt = make_term(&h, n);
        feed(vt, "\x1b[?5522$p");
        ASSERT_STR_EQ(h.out, "\x1b[?5522;0$y");
        feed(vt, "\x1b[?5522h");
        ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
        ASSERT_EQ(h.set_mode_calls, 0);
        cfr_free(vt);
    }
}

/* With the four callbacks: DECRQM answers 2 (reset), DECSET/DECRST toggle
 * the mode and report each change exactly once, and DECRQM answers 1 once
 * set. */
static void test_mode_toggle(void)
{
    Host h = { 0 };
    CfrTerm *vt = make_term(&h, 4);

    feed(vt, "\x1b[?5522$p");
    ASSERT_STR_EQ(h.out, "\x1b[?5522;2$y");

    reset_output(&h);
    feed(vt, "\x1b[?5522h");
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(h.set_mode_calls, 1);
    ASSERT_EQ(h.clip_mode_calls, 1);
    ASSERT_TRUE(h.last_clip_on);

    /* A repeated set is not a second report. */
    feed(vt, "\x1b[?5522h");
    ASSERT_EQ(h.set_mode_calls, 1);

    reset_output(&h);
    feed(vt, "\x1b[?5522$p");
    ASSERT_STR_EQ(h.out, "\x1b[?5522;1$y");

    feed(vt, "\x1b[?5522l");
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(h.set_mode_calls, 2);
    ASSERT_EQ(h.clip_mode_calls, 2);
    ASSERT_FALSE(h.last_clip_on);

    reset_output(&h);
    feed(vt, "\x1b[?5522$p");
    ASSERT_STR_EQ(h.out, "\x1b[?5522;2$y");
    cfr_free(vt);
}

/* cfr_reset_input_state clears the mode and tells the host. */
static void test_input_reset_clears_mode(void)
{
    Host h = { 0 };
    CfrTerm *vt = make_term(&h, 4);

    feed(vt, "\x1b[?5522h");
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(h.clip_mode_calls, 1);

    cfr_reset_input_state(vt);
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(h.clip_mode_calls, 2);
    ASSERT_FALSE(h.last_clip_on);

    /* Already off: no second report. */
    cfr_reset_input_state(vt);
    ASSERT_EQ(h.clip_mode_calls, 2);
    cfr_free(vt);
}

/* RIS clears the mode and tells the host. */
static void test_ris_clears_mode(void)
{
    Host h = { 0 };
    CfrTerm *vt = make_term(&h, 4);

    feed(vt, "\x1b[?5522h");
    ASSERT_TRUE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(h.clip_mode_calls, 1);

    feed(vt, "\x1b"
             "c");
    ASSERT_FALSE(cfr_get_mode(vt, CFR_MODE_CLIPBOARD_EVENTS));
    ASSERT_EQ(h.clip_mode_calls, 2);
    ASSERT_FALSE(h.last_clip_on);
    cfr_free(vt);
}

/* ------------------------------------------------------------------ */
/* C2: read requests, replies and paste events                         */
/* ------------------------------------------------------------------ */

/* A list-only request (`payload "."`) answers with the MIME list plus a
 * trailing newline. */
static void test_list_request(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    CfrTerm *vt = make_term(&h, 4);

    feed(vt, "\x1b]5522;type=read;Lg==\x1b\\");
    ASSERT_EQ(h.allowed_calls, 1);
    ASSERT_TRUE(h.last_list_only);
    ASSERT_FALSE(h.last_primary);
    ASSERT_STR_EQ(h.last_id, "");
    ASSERT_STR_EQ(h.last_pw, "");
    ASSERT_STR_EQ(h.last_name, "");
    ASSERT_STR_EQ(h.last_mimes, "");
    ASSERT_STR_EQ(h.out,
                  "\x1b]5522;type=read:status=OK\x1b\\"
                  "\x1b]5522;type=read:status=DATA:mime=Lg==;"
                  "aW1hZ2UvcG5nIHRleHQvcGxhaW4K\x1b\\"
                  "\x1b]5522;type=read:status=DONE\x1b\\");
    ASSERT_EQ(h.mimes_calls, 1);
    ASSERT_EQ(h.free_calls, 1);
    ASSERT_EQ(h.outstanding, 0);
    cfr_free(vt);
}

/* A data request for text/plain answers OK, one DATA chunk, DONE. */
static void test_data_request(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    CfrTerm *vt = make_term(&h, 4);

    feed(vt, "\x1b]5522;type=read;dGV4dC9wbGFpbg==\x1b\\");
    ASSERT_EQ(h.allowed_calls, 1);
    ASSERT_FALSE(h.last_list_only);
    ASSERT_STR_EQ(h.last_mimes, "text/plain");
    ASSERT_STR_EQ(h.out,
                  "\x1b]5522;type=read:status=OK\x1b\\"
                  "\x1b]5522;type=read:status=DATA:mime=dGV4dC9wbGFpbg==;"
                  "aGVsbG8=\x1b\\"
                  "\x1b]5522;type=read:status=DONE\x1b\\");
    ASSERT_EQ(h.data_calls, 1);
    ASSERT_EQ(h.free_calls, 2);
    ASSERT_EQ(h.outstanding, 0);
    cfr_free(vt);
}

/* A 10000-byte type is chunked at 4096 raw bytes: 4096, 4096, 1808. */
static void test_image_chunks(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    CfrTerm *vt = make_term(&h, 4);

    feed(vt, "\x1b]5522;type=read;aW1hZ2UvcG5n\x1b\\");

    size_t pos = 0;
    Packet pkt;
    ASSERT_TRUE(next_packet(h.out, h.out_len, &pos, &pkt));
    ASSERT_TRUE(pkt_eq(pkt, "\x1b]5522;type=read:status=OK"));

    size_t expected_sizes[3] = { 4096, 4096, 1808 };
    size_t consumed = 0;
    uint8_t buf[8192];
    for (size_t c = 0; c < 3; c++) {
        ASSERT_TRUE(next_packet(h.out, h.out_len, &pos, &pkt));
        ASSERT_TRUE(pkt_has(pkt, ":status=DATA"));
        const char *payload = NULL;
        size_t plen = 0;
        ASSERT_TRUE(data_payload(pkt, &payload, &plen));
        size_t n = b64_decode(payload, plen, buf, sizeof(buf));
        ASSERT_EQ(n, expected_sizes[c]);
        for (size_t i = 0; i < n; i++)
            ASSERT_EQ(buf[i], (uint8_t)((consumed + i) & 0xffu));
        consumed += n;
    }
    ASSERT_EQ(consumed, (size_t)IMAGE_LEN);

    ASSERT_TRUE(next_packet(h.out, h.out_len, &pos, &pkt));
    ASSERT_TRUE(pkt_eq(pkt, "\x1b]5522;type=read:status=DONE"));
    ASSERT_FALSE(next_packet(h.out, h.out_len, &pos, &pkt));
    ASSERT_EQ(h.data_calls, 1);
    ASSERT_EQ(h.free_calls, 2);
    ASSERT_EQ(h.outstanding, 0);
    cfr_free(vt);
}

/* Two requested types: every chunk of the first, then the second. A
 * missing type contributes nothing; a request whose types are all
 * missing is OK + DONE only. */
static void test_multiple_types(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    CfrTerm *vt = make_term(&h, 4);

    /* text/plain image/png -> hello, then the 10000-byte image. */
    feed(vt, "\x1b]5522;type=read;dGV4dC9wbGFpbiBpbWFnZS9wbmc=\x1b\\");
    ASSERT_EQ(h.data_calls, 2);
    ASSERT_EQ(h.free_calls, 3);
    ASSERT_EQ(h.outstanding, 0);

    size_t pos = 0;
    Packet pkt;
    ASSERT_TRUE(next_packet(h.out, h.out_len, &pos, &pkt));
    ASSERT_TRUE(pkt_eq(pkt, "\x1b]5522;type=read:status=OK"));

    /* The first DATA is the whole text/plain. */
    ASSERT_TRUE(next_packet(h.out, h.out_len, &pos, &pkt));
    ASSERT_TRUE(pkt_has(pkt, ":mime=dGV4dC9wbGFpbg=="));
    const char *payload = NULL;
    size_t plen = 0;
    ASSERT_TRUE(data_payload(pkt, &payload, &plen));
    uint8_t buf[8];
    ASSERT_EQ(b64_decode(payload, plen, buf, sizeof(buf)), 5);
    ASSERT_TRUE(memcmp(buf, "hello", 5) == 0);

    /* Then the three image chunks. */
    for (int c = 0; c < 3; c++) {
        ASSERT_TRUE(next_packet(h.out, h.out_len, &pos, &pkt));
        ASSERT_TRUE(pkt_has(pkt, ":mime=aW1hZ2UvcG5n"));
    }
    ASSERT_TRUE(next_packet(h.out, h.out_len, &pos, &pkt));
    ASSERT_TRUE(pkt_eq(pkt, "\x1b]5522;type=read:status=DONE"));
    ASSERT_FALSE(next_packet(h.out, h.out_len, &pos, &pkt));

    /* missing/type text/plain: the missing type is skipped. */
    reset_host_calls(&h);
    feed(vt, "\x1b]5522;type=read;bWlzc2luZy90eXBlIHRleHQvcGxhaW4=\x1b\\");
    ASSERT_STR_EQ(h.out,
                  "\x1b]5522;type=read:status=OK\x1b\\"
                  "\x1b]5522;type=read:status=DATA:mime=dGV4dC9wbGFpbg==;"
                  "aGVsbG8=\x1b\\"
                  "\x1b]5522;type=read:status=DONE\x1b\\");
    ASSERT_EQ(h.data_calls, 2);
    ASSERT_EQ(h.outstanding, 0);

    /* missing/type alone: OK then DONE only. */
    reset_host_calls(&h);
    feed(vt, "\x1b]5522;type=read;bWlzc2luZy90eXBl\x1b\\");
    ASSERT_STR_EQ(h.out, "\x1b]5522;type=read:status=OK\x1b\\"
                         "\x1b]5522;type=read:status=DONE\x1b\\");
    ASSERT_EQ(h.data_calls, 1);
    ASSERT_EQ(h.outstanding, 0);
    cfr_free(vt);
}

/* id (sanitised) echoed in every packet; loc=primary on OK only and the
 * host sees primary; pw and name decoded for the host, pw echoed in every
 * packet. */
static void test_id_loc_pw_name(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    CfrTerm *vt = make_term(&h, 4);

    feed(vt,
         "\x1b]5522;type=read:id=a-b_c.d+e/x:loc=primary:"
         "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=:name=UGFzdGUgZXZlbnQ=;"
         "dGV4dC9wbGFpbg==\x1b\\");
    ASSERT_EQ(h.allowed_calls, 1);
    ASSERT_TRUE(h.last_primary);
    ASSERT_STR_EQ(h.last_id, "a-b_c.d+ex");
    ASSERT_STR_EQ(h.last_pw, "otp-0123456789abcdef");
    ASSERT_STR_EQ(h.last_name, "Paste event");
    ASSERT_STR_EQ(h.out,
                  "\x1b]5522;type=read:status=OK:loc=primary:id=a-b_c.d+ex:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=\x1b\\"
                  "\x1b]5522;type=read:status=DATA:id=a-b_c.d+ex:"
                  "mime=dGV4dC9wbGFpbg==:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=;aGVsbG8=\x1b\\"
                  "\x1b]5522;type=read:status=DONE:id=a-b_c.d+ex:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=\x1b\\");
    ASSERT_EQ(h.outstanding, 0);
    cfr_free(vt);
}

/* allowed false -> exactly one EPERM packet, no data request. */
static void test_eperm(void)
{
    Host h = { 0 };
    h.allowed_ok = false;
    CfrTerm *vt = make_term(&h, 4);

    feed(vt, "\x1b]5522;type=read;dGV4dC9wbGFpbg==\x1b\\");
    ASSERT_STR_EQ(h.out, "\x1b]5522;type=read:status=EPERM\x1b\\");
    ASSERT_EQ(h.allowed_calls, 1);
    ASSERT_EQ(h.mimes_calls, 0);
    ASSERT_EQ(h.data_calls, 0);
    ASSERT_EQ(h.free_calls, 0);
    ASSERT_EQ(h.outstanding, 0);
    cfr_free(vt);
}

/* clipboard_mimes NULL -> exactly one ENOSYS packet. */
static void test_enosys(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    h.mimes_null = true;
    CfrTerm *vt = make_term(&h, 4);

    feed(vt, "\x1b]5522;type=read;dGV4dC9wbGFpbg==\x1b\\");
    ASSERT_STR_EQ(h.out, "\x1b]5522;type=read:status=ENOSYS\x1b\\");
    ASSERT_EQ(h.allowed_calls, 1);
    ASSERT_EQ(h.mimes_calls, 1);
    ASSERT_EQ(h.data_calls, 0);
    ASSERT_EQ(h.free_calls, 0);
    ASSERT_EQ(h.outstanding, 0);
    cfr_free(vt);
}

/* Malformed requests are ignored with no output and no host call. */
static void test_ignored_requests(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    CfrTerm *vt = make_term(&h, 4);

    /* Bad base64 in the payload. */
    feed(vt, "\x1b]5522;type=read;!!!\x1b\\");
    feed(vt, "\x1b]5522;type=read;Lg=\x1b\\");
    feed(vt, "\x1b]5522;type=read;Lg=a\x1b\\");
    /* Whitespace in the payload is not accepted by the strict check. */
    feed(vt, "\x1b]5522;type=read;Lg== \x1b\\");
    /* Bad base64 in pw and name. */
    feed(vt, "\x1b]5522;type=read:pw=*!;Lg==\x1b\\");
    feed(vt, "\x1b]5522;type=read:name=YWJ;Lg==\x1b\\");
    /* Empty payload, with and without the ';'. */
    feed(vt, "\x1b]5522;type=read;\x1b\\");
    feed(vt, "\x1b]5522;type=read\x1b\\");
    /* A MIME word with a control byte. */
    feed(vt, "\x1b]5522;type=read;dGV4dC8BcGxhaW4=\x1b\\");
    /* 17 words, and a space around / inside the list. */
    feed(vt,
         "\x1b]5522;type=read;"
         "YTAgYTEgYTIgYTMgYTQgYTUgYTYgYTcgYTggYTkgYTEwIGExMSBhMTIgYTEzIGEx"
         "NCBhMTUgYTE2\x1b\\");
    feed(vt, "\x1b]5522;type=read;IHRleHQvcGxhaW4=\x1b\\");
    feed(vt, "\x1b]5522;type=read;dGV4dCAgcGxhaW4=\x1b\\");
    feed(vt, "\x1b]5522;type=read;dGV4dC9wbGFpbiA=\x1b\\");

    /* Metadata over 1024 bytes. */
    char big[1200];
    int n = snprintf(big, sizeof(big), "\x1b]5522;type=read:");
    for (int i = 0; i < 1020; i++)
        big[n++] = 'a';
    memcpy(big + n, ";Lg==\x1b\\", 8);
    n += 8;
    big[n] = '\0';
    feed(vt, big);

    ASSERT_STR_EQ(h.out, "");
    ASSERT_EQ(h.allowed_calls, 0);
    ASSERT_EQ(h.mimes_calls, 0);
    ASSERT_EQ(h.data_calls, 0);

    /* The same host still answers a valid request afterwards. */
    feed(vt, "\x1b]5522;type=read;dGV4dC9wbGFpbg==\x1b\\");
    ASSERT_EQ(h.allowed_calls, 1);
    ASSERT_TRUE(strstr(h.out, ":status=OK") != NULL);
    ASSERT_EQ(h.outstanding, 0);
    cfr_free(vt);
}

/* `type=write` / `wdata` and a read without the installed callbacks are
 * passed to the generic osc callback untouched. */
static void test_generic_fallthrough(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    CfrTerm *vt = make_term(&h, 4);

    feed(vt, "\x1b]5522;type=write;Lg==\x1b\\");
    ASSERT_EQ(h.osc_calls, 1);
    ASSERT_EQ(h.osc_code, 5522);
    ASSERT_STR_EQ(h.osc_body, "type=write;Lg==");
    ASSERT_EQ(h.allowed_calls, 0);

    feed(vt, "\x1b]5522;type=wdata;Lg==\x1b\\");
    ASSERT_EQ(h.osc_calls, 2);
    ASSERT_EQ(h.osc_code, 5522);
    ASSERT_STR_EQ(h.osc_body, "type=wdata;Lg==");

    /* No type key at all: not ours. */
    feed(vt, "\x1b]5522;pw=YWJj;Lg==\x1b\\");
    ASSERT_EQ(h.osc_calls, 3);
    ASSERT_STR_EQ(h.osc_body, "pw=YWJj;Lg==");
    ASSERT_EQ(h.allowed_calls, 0);
    ASSERT_EQ(h.out_len, 0);

    cfr_free(vt);

    /* Not installed: a read goes straight to the generic callback. */
    Host h2 = { 0 };
    CfrTerm *vt2 = make_term(&h2, 0);
    feed(vt2, "\x1b]5522;type=read;Lg==\x1b\\");
    ASSERT_EQ(h2.osc_calls, 1);
    ASSERT_EQ(h2.osc_code, 5522);
    ASSERT_STR_EQ(h2.osc_body, "type=read;Lg==");
    ASSERT_EQ(h2.out_len, 0);
    cfr_free(vt2);
}

/* Paste event: mode off -> false and nothing emitted; mode on -> OK, DATA
 * with the list plus newline (mime "."), DONE, all carrying pw. */
static void test_paste_event(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    CfrTerm *vt = make_term(&h, 4);

    ASSERT_FALSE(cfr_clipboard_paste_event(vt, false, "otp"));
    ASSERT_STR_EQ(h.out, "");
    ASSERT_EQ(h.mimes_calls, 0);

    feed(vt, "\x1b[?5522h");
    reset_output(&h);

    ASSERT_TRUE(
        cfr_clipboard_paste_event(vt, false, "otp-0123456789abcdef"));
    ASSERT_STR_EQ(h.out,
                  "\x1b]5522;type=read:status=OK:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=\x1b\\"
                  "\x1b]5522;type=read:status=DATA:mime=Lg==:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=;"
                  "aW1hZ2UvcG5nIHRleHQvcGxhaW4K\x1b\\"
                  "\x1b]5522;type=read:status=DONE:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=\x1b\\");
    ASSERT_EQ(h.outstanding, 0);

    /* Primary variant: loc=primary on OK only. */
    reset_output(&h);
    ASSERT_TRUE(cfr_clipboard_paste_event(vt, true, "otp-0123456789abcdef"));
    ASSERT_STR_EQ(h.out,
                  "\x1b]5522;type=read:status=OK:loc=primary:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=\x1b\\"
                  "\x1b]5522;type=read:status=DATA:mime=Lg==:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=;"
                  "aW1hZ2UvcG5nIHRleHQvcGxhaW4K\x1b\\"
                  "\x1b]5522;type=read:status=DONE:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=\x1b\\");
    ASSERT_EQ(h.outstanding, 0);

    /* Empty list: a DATA packet with mime "." and no payload part. */
    h.mimes_empty = true;
    reset_output(&h);
    ASSERT_TRUE(cfr_clipboard_paste_event(vt, false, "otp-0123456789abcdef"));
    ASSERT_STR_EQ(h.out,
                  "\x1b]5522;type=read:status=OK:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=\x1b\\"
                  "\x1b]5522;type=read:status=DATA:mime=Lg==:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=\x1b\\"
                  "\x1b]5522;type=read:status=DONE:"
                  "pw=b3RwLTAxMjM0NTY3ODlhYmNkZWY=\x1b\\");
    ASSERT_EQ(h.outstanding, 0);
    h.mimes_empty = false;

    /* No such clipboard -> false, nothing emitted. */
    h.mimes_null = true;
    reset_output(&h);
    ASSERT_FALSE(
        cfr_clipboard_paste_event(vt, false, "otp-0123456789abcdef"));
    ASSERT_STR_EQ(h.out, "");
    h.mimes_null = false;

    /* Empty or missing password -> false. */
    reset_output(&h);
    ASSERT_FALSE(cfr_clipboard_paste_event(vt, false, ""));
    ASSERT_FALSE(cfr_clipboard_paste_event(vt, false, NULL));
    ASSERT_STR_EQ(h.out, "");

    cfr_free(vt);

    /* Not installed -> false even with a password. */
    Host h2 = { 0 };
    CfrTerm *vt2 = make_term(&h2, 0);
    ASSERT_FALSE(cfr_clipboard_paste_event(vt2, false, "otp"));
    ASSERT_STR_EQ(h2.out, "");
    cfr_free(vt2);
}

/* Chunk boundary: 4096 bytes is one DATA, 4097 is two; a zero-length
 * type emits no DATA at all. */
static void test_chunk_boundary(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    h.text_custom = true;
    uint8_t buf4097[4097];
    for (size_t i = 0; i < sizeof(buf4097); i++)
        buf4097[i] = (uint8_t)('a' + (i % 26u));
    h.text_buf = buf4097;
    CfrTerm *vt = make_term(&h, 4);

    /* Exactly 4096 -> OK, one DATA, DONE. */
    h.text_len = 4096;
    feed(vt, "\x1b]5522;type=read;dGV4dC9wbGFpbg==\x1b\\");
    size_t pos = 0;
    Packet pkt;
    int data_pkts = 0;
    while (next_packet(h.out, h.out_len, &pos, &pkt)) {
        if (pkt_has(pkt, ":status=DATA"))
            data_pkts++;
    }
    ASSERT_EQ(data_pkts, 1);
    ASSERT_EQ(h.data_calls, 1);
    ASSERT_EQ(h.outstanding, 0);

    /* 4097 -> OK, two DATA, DONE (4096 + 1). */
    reset_host_calls(&h);
    h.text_len = 4097;
    feed(vt, "\x1b]5522;type=read;dGV4dC9wbGFpbg==\x1b\\");
    pos = 0;
    size_t sizes[4];
    int sidx = 0;
    while (next_packet(h.out, h.out_len, &pos, &pkt)) {
        if (!pkt_has(pkt, ":status=DATA"))
            continue;
        const char *payload = NULL;
        size_t plen = 0;
        ASSERT_TRUE(data_payload(pkt, &payload, &plen));
        uint8_t dec[8192];
        sizes[sidx++] = b64_decode(payload, plen, dec, sizeof(dec));
    }
    ASSERT_EQ(sidx, 2);
    ASSERT_EQ(sizes[0], 4096);
    ASSERT_EQ(sizes[1], 1);
    ASSERT_EQ(h.data_calls, 1);
    ASSERT_EQ(h.outstanding, 0);

    /* Zero-length type: OK then DONE only. */
    reset_host_calls(&h);
    h.text_len = 0;
    feed(vt, "\x1b]5522;type=read;dGV4dC9wbGFpbg==\x1b\\");
    ASSERT_STR_EQ(h.out, "\x1b]5522;type=read:status=OK\x1b\\"
                         "\x1b]5522;type=read:status=DONE\x1b\\");
    ASSERT_EQ(h.data_calls, 1);
    ASSERT_EQ(h.outstanding, 0);
    cfr_free(vt);
}

/* A request split across two cfr_input_write calls (inside the payload)
 * is answered exactly once. */
static void test_split_request(void)
{
    Host h = { 0 };
    h.allowed_ok = true;
    CfrTerm *vt = make_term(&h, 4);

    const char *req = "\x1b]5522;type=read;dGV4dC9wbGFpbg==\x1b\\";
    size_t rlen = strlen(req);
    feed_n(vt, req, 24);
    ASSERT_STR_EQ(h.out, "");
    ASSERT_EQ(h.allowed_calls, 0);
    feed_n(vt, req + 24, rlen - 24);

    ASSERT_EQ(h.allowed_calls, 1);
    ASSERT_STR_EQ(h.out,
                  "\x1b]5522;type=read:status=OK\x1b\\"
                  "\x1b]5522;type=read:status=DATA:mime=dGV4dC9wbGFpbg==;"
                  "aGVsbG8=\x1b\\"
                  "\x1b]5522;type=read:status=DONE\x1b\\");
    ASSERT_EQ(h.outstanding, 0);
    cfr_free(vt);
}

int main(int argc, char **argv)
{
    test_parse_args(argc, argv);

    RUN_TEST(test_not_installed);
    RUN_TEST(test_partial_callbacks_not_installed);
    RUN_TEST(test_mode_toggle);
    RUN_TEST(test_input_reset_clears_mode);
    RUN_TEST(test_ris_clears_mode);
    RUN_TEST(test_list_request);
    RUN_TEST(test_data_request);
    RUN_TEST(test_image_chunks);
    RUN_TEST(test_multiple_types);
    RUN_TEST(test_id_loc_pw_name);
    RUN_TEST(test_eperm);
    RUN_TEST(test_enosys);
    RUN_TEST(test_ignored_requests);
    RUN_TEST(test_generic_fallthrough);
    RUN_TEST(test_paste_event);
    RUN_TEST(test_chunk_boundary);
    RUN_TEST(test_split_request);

    TEST_SUMMARY();
}
