/* tests/test_cfr_graphics.c — kitty graphics protocol TDD tests */

#include "coffer_internal.h"
#include "test_helpers.h"
#include <coffer/coffer.h>

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

/* --------------------------------------------------------------- */
/* Test harness                                                    */
/* --------------------------------------------------------------- */

/* Abort the suite instead of hanging if a feed spins forever. POSIX
 * has alarm(); Windows gets a one-shot watchdog thread. */
#ifdef _WIN32
static HANDLE g_watchdog_event;

static DWORD WINAPI watchdog_thread(LPVOID arg)
{
    (void)arg;
    if (WaitForSingleObject(g_watchdog_event, 10000) == WAIT_TIMEOUT) {
        fputs("test_cfr_graphics: timed out after 10s\n", stderr);
        _exit(1);
    }
    return 0;
}

static void watchdog_arm(void)
{
    g_watchdog_event = CreateEvent(NULL, TRUE, FALSE, NULL);
    HANDLE thread = CreateThread(NULL, 0, watchdog_thread, NULL, 0, NULL);
    if (thread) {
        CloseHandle(thread);
    }
}

static void watchdog_disarm(void)
{
    if (g_watchdog_event) {
        SetEvent(g_watchdog_event);
    }
}
#else
static void watchdog_arm(void)
{
    alarm(10);
}

static void watchdog_disarm(void)
{
    alarm(0);
}
#endif

static char g_output[1024];
static size_t g_output_len;

/* Damage tracking: the host repaints only the rows coffer reports as
 * damaged. A kitty placement that reports nothing is a placement the
 * host never draws — the image lands as a blank space. */
static int g_damage_calls;
static int g_damage_min_row;
static int g_damage_max_row;

static void on_damage(CfrRect r, void *u)
{
    (void)u;
    g_damage_calls++;
    if (g_damage_calls == 1) {
        g_damage_min_row = r.start_row;
        g_damage_max_row = r.end_row;
        return;
    }
    if (r.start_row < g_damage_min_row)
        g_damage_min_row = r.start_row;
    if (r.end_row > g_damage_max_row)
        g_damage_max_row = r.end_row;
}

/* Image-channel capture: placement pixels (kitty/sixel/Lottie) must report
 * here, NOT through on_damage, so the host can redraw an image without
 * re-rendering the text grid over it. */
static int g_image_calls;
static int g_image_min_row;
static int g_image_max_row;

static void on_image_damage(CfrRect r, void *u)
{
    (void)u;
    g_image_calls++;
    if (g_image_calls == 1) {
        g_image_min_row = r.start_row;
        g_image_max_row = r.end_row;
        return;
    }
    if (r.start_row < g_image_min_row)
        g_image_min_row = r.start_row;
    if (r.end_row > g_image_max_row)
        g_image_max_row = r.end_row;
}

static void on_output(const uint8_t *bytes, size_t len, void *u)
{
    (void)u;
    if (g_output_len + len >= sizeof(g_output))
        return;
    memcpy(g_output + g_output_len, bytes, len);
    g_output_len += len;
    g_output[g_output_len] = '\0';
}

static CfrTerm *make_term(int rows, int cols)
{
    CfrConfig cfg = CFR_CONFIG_DEFAULTS;
    cfg.rows = rows;
    cfg.cols = cols;
    cfg.cell_w_px = 10;
    cfg.cell_h_px = 6;
    CfrTerm *vt = cfr_new(&cfg);
    CfrCallbacks cb = { 0 };
    cb.output = on_output;
    cb.damage = on_damage;
    cb.image_damage = on_image_damage;
    cfr_set_callbacks(vt, &cb, NULL);
    cfr_set_cell_pixels(vt, 10, 6);
    g_output_len = 0;
    g_output[0] = '\0';
    g_damage_calls = 0;
    g_damage_min_row = 0;
    g_damage_max_row = 0;
    g_image_calls = 0;
    g_image_min_row = 0;
    g_image_max_row = 0;
    return vt;
}

static void feed(CfrTerm *vt, const char *s)
{
    cfr_input_write(vt, (const uint8_t *)s, strlen(s));
}

/* Make a tiny 2x2 RGBA buffer. */
static uint8_t *make_rgba(int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    uint8_t *buf = malloc((size_t)w * (size_t)h * 4);
    for (int i = 0; i < w * h; i++) {
        buf[i * 4 + 0] = r;
        buf[i * 4 + 1] = g;
        buf[i * 4 + 2] = b;
        buf[i * 4 + 3] = a;
    }
    return buf;
}

/* Base64-encode a small buffer (for test payloads). */
static void b64_encode(const uint8_t *data, size_t len, char *out)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t oi = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len)
            v |= (uint32_t)data[i + 1] << 8;
        if (i + 2 < len)
            v |= data[i + 2];
        out[oi++] = tbl[(v >> 18) & 63];
        out[oi++] = tbl[(v >> 12) & 63];
        out[oi++] = (i + 1 < len) ? tbl[(v >> 6) & 63] : '=';
        out[oi++] = (i + 2 < len) ? tbl[v & 63] : '=';
    }
    out[oi] = '\0';
}

/* --------------------------------------------------------------- */
/* 1. APC router: G prefix → graphics, else → lottie             */
/* --------------------------------------------------------------- */

static void test_apc_router_graphics(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* Send a kitty query: ESC _ G a=q,i=1 ESC \ */
    feed(vt, "\x1b_Ga=q,i=1\x1b\\");

    /* Should get a response (OK) via output callback */
    ASSERT_TRUE(g_output_len > 0);
    ASSERT_TRUE(strstr(g_output, "OK") != NULL);

    cfr_free(vt);
}

static void test_apc_router_lottie(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* Send a non-G APC (Lottie JSON) — should not crash and not
     * produce a kitty graphics response. */
    feed(vt, "\x1b{\"cmd\":\"noop\"}\x1b\\");
    /* No kitty response expected (lottie may or may not respond) */

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 2. Query (a=q) — responds with OK                               */
/* --------------------------------------------------------------- */

static void test_query(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b_Ga=q,i=42\x1b\\");
    ASSERT_TRUE(g_output_len > 0);
    ASSERT_TRUE(strstr(g_output, "i=42") != NULL);
    ASSERT_TRUE(strstr(g_output, "OK") != NULL);
    cfr_free(vt);
}

static void test_query_capabilities(void)
{
    CfrTerm *vt = make_term(24, 80);
    feed(vt, "\x1b_Ga=q,i=0\x1b\\");
    ASSERT_TRUE(g_output_len > 0);
    ASSERT_TRUE(strstr(g_output, "i=0") != NULL);
    ASSERT_TRUE(strstr(g_output, "flags=") != NULL);
    cfr_free(vt);
}

static void test_query_quiet(void)
{
    CfrTerm *vt = make_term(24, 80);
    /* q=2 suppresses all responses */
    feed(vt, "\x1b_Ga=q,i=1,q=2\x1b\\");
    ASSERT_EQ(g_output_len, (size_t)0);
    cfr_free(vt);
}

/* Feature queries (e=) echo exactly the keys we support. U=1 is NOT
 * echoed: Unicode placeholders are not implemented, and advertising
 * them would break clients that rely on the reply. */
static void test_feature_queries(void)
{
    CfrTerm *vt = make_term(24, 80);

    g_output_len = 0;
    feed(vt, "\x1b_Ga=q,i=31,e=T,U=1,C=1\x1b\\");
    ASSERT_TRUE(strstr(g_output, "e=T") != NULL);
    ASSERT_TRUE(strstr(g_output, "C=1") != NULL);
    ASSERT_TRUE(strstr(g_output, "U=1") == NULL);

    g_output_len = 0;
    feed(vt, "\x1b_Ga=q,i=32,e=f,r=1,X=1\x1b\\");
    ASSERT_TRUE(strstr(g_output, "e=f") != NULL);
    ASSERT_TRUE(strstr(g_output, "r=1") != NULL);
    ASSERT_TRUE(strstr(g_output, "X=1") != NULL);

    g_output_len = 0;
    feed(vt, "\x1b_Ga=q,i=33,e=a,s=3,v=1\x1b\\");
    ASSERT_TRUE(strstr(g_output, "e=a") != NULL);
    ASSERT_TRUE(strstr(g_output, "s=3") != NULL);
    ASSERT_TRUE(strstr(g_output, "v=1") != NULL);

    g_output_len = 0;
    feed(vt, "\x1b_Ga=q,i=34,e=c,r=2,c=3\x1b\\");
    ASSERT_TRUE(strstr(g_output, "e=c") != NULL);
    ASSERT_TRUE(strstr(g_output, "r=2") != NULL);
    ASSERT_TRUE(strstr(g_output, "c=3") != NULL);

    g_output_len = 0;
    feed(vt, "\x1b_Ga=q,i=35,e=d,d=a\x1b\\");
    ASSERT_TRUE(strstr(g_output, "e=d") != NULL);
    ASSERT_TRUE(strstr(g_output, "d=a") != NULL);

    /* The delete echo never claims an unsupported key. */
    g_output_len = 0;
    feed(vt, "\x1b_Ga=q,i=36,e=d,d=g\x1b\\");
    ASSERT_TRUE(strstr(g_output, "d=g") == NULL);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 3. Transmit (a=t) — RGBA stored with IMG_SRC_KITTY             */
/* --------------------------------------------------------------- */

static void test_transmit_rgba(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* 2x2 RGBA red, opaque */
    uint8_t rgba[2 * 2 * 4] = { 255, 0, 0, 255, 255, 0, 0, 255,
                                255, 0, 0, 255, 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);

    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=1;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].source, IMG_SRC_KITTY);
    ASSERT_EQ(imgs[0].width_px, 2);
    ASSERT_EQ(imgs[0].height_px, 2);
    ASSERT_EQ(imgs[0].rgba[0], 255);
    ASSERT_EQ(imgs[0].rgba[3], 255);

    /* Should also have emitted an OK response */
    ASSERT_TRUE(strstr(g_output, "OK") != NULL);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 4. Transmit with intermediate alpha                             */
/* --------------------------------------------------------------- */

static void test_transmit_alpha(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* 1x1 RGBA with alpha=128 */
    uint8_t rgba[4] = { 100, 200, 50, 128 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);

    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].rgba[0], 100);
    ASSERT_EQ(imgs[0].rgba[1], 200);
    ASSERT_EQ(imgs[0].rgba[2], 50);
    ASSERT_EQ(imgs[0].rgba[3], 128);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 5. Delete visible placements (a=d, bare and d=a) — soft/free    */
/* --------------------------------------------------------------- */

/* kitty's delete table: the lowercase form removes placements and
 * keeps the image data (so the image can be re-displayed without
 * re-sending); the uppercase form also frees the data. d=a targets
 * the placements VISIBLE on screen, not the whole set, and a bare
 * a=d is the same as d=a. */
static void test_delete_all(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* Transmit and place (a=T) so there is a visible placement. */
    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    /* Bare a=d ≡ d=a: the visible placements go, the data stays. */
    g_output_len = 0;
    feed(vt, "\x1b_Ga=d\x1b\\");
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);

    /* The image is re-placeable without re-sending. */
    feed(vt, "\x1b_Ga=p,i=1,U=1\x1b\\");
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    /* The uppercase form frees the data the placement left behind. */
    feed(vt, "\x1b_Ga=d,d=A\x1b\\");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);

    cfr_free(vt);
}

/* d=a removes only the VISIBLE placements: an image whose placement
 * scrolled into the scrollback is not on screen and survives, data
 * and all. */
static void test_delete_all_keeps_scrolled_placements(void)
{
    CfrTerm *vt = make_term(6, 20);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=1,c=2,r=2;%s\x1b\\", b64);
    feed(vt, seq);

    /* Scroll the placement well out of the viewport. */
    feed(vt, "\x1b[6;1H");
    feed(vt, "\n\n\n\n\n\n\n");

    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);
    ASSERT_TRUE(pls[0].row < 0);
    ASSERT_TRUE(pls[0].row + pls[0].rows - 1 < 0); /* fully off-screen */

    feed(vt, "\x1b_Ga=d,d=a\x1b\\");
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1); /* the scrollback placement stays */
    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1); /* and the image data */

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 6. OSC 5555 carrier routes to graphics                           */
/* --------------------------------------------------------------- */

static void test_osc5555_carrier(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* OSC 5555 with a raw kitty query (NOT base64 — kitty over
     * OSC 5555 sends the raw G... payload, not base64-encoded).
     * The Lottie path uses base64, but kitty uses raw text. */
    feed(vt, "\x1b]5555;Ga=q,i=1\x07");

    /* Should get a kitty response */
    ASSERT_TRUE(g_output_len > 0);
    ASSERT_TRUE(strstr(g_output, "OK") != NULL);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 7. Transmit stores image under the client-assigned id           */
/* --------------------------------------------------------------- */

static void test_transmit_client_id(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=42;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ((long long)imgs[0].id, 42);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 7a. Image numbers (I=): the terminal assigns the id             */
/* --------------------------------------------------------------- */

/* "When creating a new image, even if an existing image has the same
 * number a new one is created. And the terminal will reply with the id
 * of the newly created image." The I= key is a number the client picks
 * to avoid waiting for the reply; the engine assigns the real id. */
static void test_transmit_image_number_assigns_id(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,I=13;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_TRUE(imgs[0].id != 13); /* the id is the terminal's */
    ASSERT_EQ(vt->images->imgs[0].image_num, 13);
    ASSERT_EQ(vt->images->imgs[0].has_image_num, 1);

    /* The reply carries both the assigned id and the number. */
    ASSERT_TRUE(strstr(g_output, "I=13") != NULL);
    ASSERT_TRUE(strstr(g_output, "OK") != NULL);

    cfr_free(vt);
}

/* Two transmits under the same number are two images; the number names
 * the NEWEST one, and a placement resolves to it. */
static void test_image_number_names_the_newest(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t red[4] = { 255, 0, 0, 255 };
    uint8_t green[4] = { 0, 255, 0, 255 };
    char b64[64];
    char seq[256];
    b64_encode(red, sizeof(red), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,I=13;%s\x1b\\", b64);
    feed(vt, seq);
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,I=13;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 2);

    /* The placement by number lands on the second (newest) image. */
    feed(vt, "\x1b_Ga=p,I=13,U=1\x1b\\");
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);
    ASSERT_TRUE(pls[0].image_id == imgs[1].id);
    ASSERT_EQ(pls[0].image_handle, imgs[1].handle);

    /* The place reply names the resolved id and the number. */
    ASSERT_TRUE(strstr(g_output, "I=13") != NULL);

    cfr_free(vt);
}

/* A frame named by number replaces the newest image with that number
 * in place, keeping its placements. */
static void test_image_number_frame_replaces_newest(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t red[4] = { 255, 0, 0, 255 };
    uint8_t blue[4] = { 0, 0, 255, 255 };
    char b64[64];
    char seq[256];
    b64_encode(red, sizeof(red), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=T,f=32,s=1,v=1,I=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* A second image under the same number — the frame must hit this
     * one, not the first. */
    uint8_t green[4] = { 0, 255, 0, 255 };
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,I=7;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 2);

    /* The frame lands on the newest image; showing it is a=a,c=2. */
    b64_encode(blue, sizeof(blue), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=f,f=32,s=1,v=1,I=7;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b_Ga=a,I=7,c=2\x1b\\");

    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 2);
    ASSERT_EQ(imgs[1].rgba[2], 255); /* newest now blue */
    ASSERT_EQ(imgs[0].rgba[0], 255); /* first untouched */

    cfr_free(vt);
}

/* Both an image id and an image number in one command is an error, and
 * nothing is stored. */
static void test_image_number_with_id_is_error(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=1,I=13;%s\x1b\\", b64);
    feed(vt, seq);

    ASSERT_TRUE(strstr(g_output, "EINVAL") != NULL);

    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);

    cfr_free(vt);
}

/* The number space is scoped to the screen like the id space: the alt
 * screen's I=13 does not see the main screen's I=13. */
static void test_image_number_is_screen_scoped(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t red[4] = { 255, 0, 0, 255 };
    uint8_t green[4] = { 0, 255, 0, 255 };
    char b64[64];
    char seq[256];
    b64_encode(red, sizeof(red), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,I=13;%s\x1b\\", b64);
    feed(vt, seq);

    feed(vt, "\x1b[?1049h");
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,I=13;%s\x1b\\", b64);
    feed(vt, seq);

    /* The alt screen's number resolves to the alt image. */
    feed(vt, "\x1b_Ga=p,I=13,U=1\x1b\\");
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    ASSERT_TRUE(pls[0].image_handle == imgs[0].handle);
    ASSERT_EQ(imgs[0].rgba[1], 255); /* the green alt image */

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 8. Place (a=p) stores a placement with z-index                 */
/* --------------------------------------------------------------- */

static void test_place(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* A 10x10 red image. */
    uint8_t rgba[10 * 10 * 4];
    for (int i = 0; i < 10 * 10; i++) {
        rgba[i * 4 + 0] = 255;
        rgba[i * 4 + 1] = 0;
        rgba[i * 4 + 2] = 0;
        rgba[i * 4 + 3] = 255;
    }
    char b64[1024];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[2048];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=10,v=10,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* The placement sits at the cursor. x=/y=/w=/h= are the source rect
     * in pixels, c=/r= the display box in cells, and X=/Y= the offset
     * within the first cell (kitty's keys). */
    feed(vt, "\x1b_Ga=p,i=7,p=99,z=-2,x=2,y=3,w=4,h=5,c=2,r=1,X=1,Y=2\x1b\\");

    int count = 0;
    const CfrImagePlacement *pls = cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(count, 1);
    ASSERT_EQ((long long)pls[0].image_id, 7);
    ASSERT_EQ((long long)pls[0].id, 99);
    ASSERT_EQ(pls[0].z_index, -2);
    ASSERT_EQ(pls[0].col, 0); /* the cursor */
    ASSERT_EQ(pls[0].row, 0);
    ASSERT_EQ(pls[0].cols, 2);
    ASSERT_EQ(pls[0].rows, 1);
    ASSERT_EQ(pls[0].src_x, 2);
    ASSERT_EQ(pls[0].src_y, 3);
    ASSERT_EQ(pls[0].src_w, 4);
    ASSERT_EQ(pls[0].src_h, 5);
    ASSERT_EQ(pls[0].cell_off_x, 1);
    ASSERT_EQ(pls[0].cell_off_y, 2);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 8a. A placement's cell size follows the source rect's aspect   */
/* --------------------------------------------------------------- */

static void test_place_cell_size_from_aspect(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* A 20x10 image in 10x6 cells: two columns, two rows. */
    uint8_t rgba[20 * 10 * 4];
    for (int i = 0; i < 20 * 10; i++) {
        rgba[i * 4 + 0] = 255;
        rgba[i * 4 + 3] = 255;
    }
    char b64[2048];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[4096];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=20,v=10,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* No c=/r=: the image's natural size, two cells by two. */
    feed(vt, "\x1b_Ga=p,i=7,C=1\x1b\\");
    int count = 0;
    const CfrImagePlacement *pls = cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(pls[0].cols, 2);
    ASSERT_EQ(pls[0].rows, 2);

    /* Only the width is given: the height follows the image's aspect
     * ratio. Four cells are 40px wide, so the image is 20px tall,
     * which is four 6px rows. */
    feed(vt, "\x1b[2;1H"); /* a second placement needs its own anchor */
    feed(vt, "\x1b_Ga=p,i=7,c=4,C=1\x1b\\");
    pls = cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_EQ(count, 2);
    ASSERT_EQ(pls[1].cols, 4);
    ASSERT_EQ(pls[1].rows, 4);

    cfr_free(vt);
}

/* A natural-size placement (no c=/r=) derives its cell box from the
 * image's DEVICE pixels against the physical cell — the kitty
 * convention. On a 2x display a natural-size image keeps its device
 * extent (half the logical size it used to occupy); a client that wants
 * a cell-filling image sizes its raster to the cell grid. */
static void test_natural_size_placement_is_device_pixels(void)
{
    /* 12x7 opaque red RGBA. */
    static uint8_t rgba[12 * 7 * 4];
    for (size_t i = 0; i < sizeof(rgba); i += 4) {
        rgba[i + 0] = 255;
        rgba[i + 1] = 0;
        rgba[i + 2] = 0;
        rgba[i + 3] = 255;
    }
    char b64[512];
    char seq[600];

    /* Unscaled: 12x7 device px -> 2x2 cells (cell 10x6). */
    CfrTerm *vt = make_term(24, 80);
    b64_encode(rgba, sizeof(rgba), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=12,v=7,i=1;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b_Ga=p,i=1\x1b\\");
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].width_px, 12);
    ASSERT_EQ(imgs[0].height_px, 7);
    const CfrImagePlacement *pls = cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_EQ(pls[0].cols, 2);
    ASSERT_EQ(pls[0].rows, 2);
    cfr_free(vt);

    /* 2x display: cell 20x12 physical, content_scale 2. The raster's 12x7
     * device pixels are drawn 1:1, so the box is ceil(12/20) x ceil(7/12)
     * = 1x1 — the device extent does NOT double. */
    vt = make_term(24, 80);
    cfr_set_cell_pixels(vt, 20, 12);
    cfr_set_content_scale(vt, 2.0f);
    b64_encode(rgba, sizeof(rgba), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=12,v=7,i=1;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b_Ga=p,i=1\x1b\\");
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].width_px, 12);
    ASSERT_EQ(imgs[0].height_px, 7);
    pls = cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_EQ(pls[0].cols, 1); /* ceil(12 / 20) */
    ASSERT_EQ(pls[0].rows, 1); /* ceil(7 / 12) */
    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 8b. Place uses c=/r= as display size                            */
/* --------------------------------------------------------------- */

static void test_place_cursor_advance(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* c=2 r=1 display a 2x1-cell rectangle; the cursor advances by
     * the placement size. */
    feed(vt, "\x1b_Ga=p,i=7,c=2,r=1\x1b\\");

    /* The cursor advanced right 2, down 1 - 1 = 0 rows from (0,0). */
    ASSERT_EQ(vt->cursor.col, 2);
    ASSERT_EQ(vt->cursor.row, 0);

    int count = 0;
    const CfrImagePlacement *pls = cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(count, 1);
    /* Placement anchored at original cursor (0,0), 2x1 cells. */
    ASSERT_EQ(pls[0].col, 0);
    ASSERT_EQ(pls[0].row, 0);
    ASSERT_EQ(pls[0].cols, 2);
    ASSERT_EQ(pls[0].rows, 1);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 8c. Virtual placement (U=1) — cursor is not advanced            */
/* --------------------------------------------------------------- */

static void test_place_virtual(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* A virtual placement leaves the cursor where it is. */
    feed(vt, "\x1b_Ga=p,i=7,U=1\x1b\\");
    ASSERT_EQ(vt->cursor.col, 0);
    ASSERT_EQ(vt->cursor.row, 0);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 8d. Relative placement (P= parent id, H=/V= offset)            */
/* --------------------------------------------------------------- */

static void test_place_relative(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];

    /* Parent placement at cell (5,6): a placement takes the cursor's
     * position, so move the cursor there first. */
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b[7;6H"); /* CUP to cell (row 6, col 5) */
    feed(vt, "\x1b_Ga=p,i=7,p=100,U=1\x1b\\");

    /* Child relative to parent 100, offset H=2 V=3 (cells). */
    uint8_t rgba2[4] = { 0, 255, 0, 255 };
    b64_encode(rgba2, sizeof(rgba2), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=8;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b_Ga=p,i=8,P=100,H=2,V=3,U=1\x1b\\");

    int count = 0;
    const CfrImagePlacement *pls = cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(count, 2);

    /* Find the child (image_id 8). */
    const CfrImagePlacement *child = NULL;
    for (int i = 0; i < count; i++)
        if (pls[i].image_id == 8)
            child = &pls[i];
    ASSERT_NOT_NULL(child);
    ASSERT_EQ(child->col, 7); /* 5 + 2 */
    ASSERT_EQ(child->row, 9); /* 6 + 3 */

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 9. Delete by image id (d=i) — placement by id is d=i with p=    */
/* --------------------------------------------------------------- */

/* kitty's table: d=i removes the placements of the named image and
 * keeps its data (lowercase), d=I also frees the data; adding p=
 * limits the command to that one placement. d=p is NOT placement-by-id
 * — it means "placements intersecting the cell x=,y=". */
static void test_delete_by_id(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b_Ga=p,i=7,p=99,z=0,x=0,y=0\x1b\\");

    int count = 0;
    cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_EQ(count, 1);

    /* Delete the placement by its id (image id + placement id). */
    feed(vt, "\x1b_Ga=d,d=i,i=7,p=99\x1b\\");
    cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_EQ(count, 0);

    /* The lowercase delete keeps the image data for re-display. */
    int ic = 0;
    cfr_get_images(vt, &ic);
    ASSERT_EQ(ic, 1);

    /* Re-place from the kept data, then d=i removes the placement. */
    feed(vt, "\x1b_Ga=p,i=7,U=1\x1b\\");
    cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_EQ(count, 1);
    feed(vt, "\x1b_Ga=d,d=i,i=7\x1b\\");
    cfr_img_get_placements(vt, vt->images, &count);
    ASSERT_EQ(count, 0);
    cfr_get_images(vt, &ic);
    ASSERT_EQ(ic, 1); /* soft: the data is still there */

    /* The uppercase form frees the data. */
    feed(vt, "\x1b_Ga=d,d=I,i=7\x1b\\");
    cfr_get_images(vt, &ic);
    ASSERT_EQ(ic, 0);

    cfr_free(vt);
}

/* d=p intersects the cell named by x=/y= (1-based), not the placement
 * id. */
static void test_delete_by_cell(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* A placement at row 5, col 3. */
    feed(vt, "\x1b[6;4H");
    feed(vt, "\x1b_Ga=p,i=7,U=1\x1b\\");
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    /* A cell it does not cover leaves it alone. */
    feed(vt, "\x1b_Ga=d,d=p,x=1,y=1\x1b\\");
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    /* The 1-based cell (4, 6) it sits on removes it. */
    feed(vt, "\x1b_Ga=d,d=p,x=4,y=6\x1b\\");
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);

    cfr_free(vt);
}

/* d=c deletes the placements under the cursor, d=x a column and d=y a
 * row (all 1-based). */
static void test_delete_cursor_column_row(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];

    /* Three placements: i=1 at (row 2, col 2), i=2 at (row 2, col 4),
     * i=3 at (row 4, col 2), all 1-based. */
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b[2;2H");
    feed(vt, "\x1b_Ga=p,i=1,U=1\x1b\\");
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,i=2;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b[2;4H");
    feed(vt, "\x1b_Ga=p,i=2,U=1\x1b\\");
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,i=3;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b[4;2H");
    feed(vt, "\x1b_Ga=p,i=3,U=1\x1b\\");

    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 3);

    /* d=x: column 4 takes the i=2 placement. */
    feed(vt, "\x1b_Ga=d,d=x,x=4\x1b\\");
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 2);

    /* d=y: row 2 takes the i=1 placement. */
    feed(vt, "\x1b_Ga=d,d=y,y=2\x1b\\");
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    /* d=c: the placement under the cursor (park on it). */
    feed(vt, "\x1b[4;2H");
    feed(vt, "\x1b_Ga=d,d=c\x1b\\");
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);

    cfr_free(vt);
}

/* d=z picks a z-index; d=q a cell plus z-index. */
static void test_delete_by_z_index(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];

    /* Two images stacked on the same cell with different z-index. */
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b_Ga=p,i=1,U=1,z=0\x1b\\");
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,i=2;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b_Ga=p,i=2,U=1,z=2\x1b\\");

    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 2);

    /* d=z,z=0 removes the ground layer only. */
    feed(vt, "\x1b_Ga=d,d=z,z=0\x1b\\");
    pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ(pls[0].z_index, 2);

    /* d=q with the other z-index at the stacked cell removes the rest. */
    feed(vt, "\x1b_Ga=d,d=q,x=1,y=1,z=2\x1b\\");
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);

    cfr_free(vt);
}

/* d=r deletes the placements of every image whose id lies in the
 * x=..y= range; d=R frees those images' data as well. */
static void test_delete_by_id_range(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];

    int id;
    for (id = 10; id <= 30; id += 10) {
        snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,i=%d;%s\x1b\\",
                 id, b64);
        feed(vt, seq);
        snprintf(seq, sizeof(seq), "\x1b_Ga=p,i=%d,U=1\x1b\\", id);
        feed(vt, seq);
    }

    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 3);

    /* The range takes i=20's placement only. */
    feed(vt, "\x1b_Ga=d,d=r,x=15,y=25\x1b\\");
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 2);
    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 3); /* soft: all data stays */

    /* d=R frees the ranged image's data, not the neighbours'. */
    feed(vt, "\x1b_Ga=d,d=R,x=15,y=25\x1b\\");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 2);

    cfr_free(vt);
}

/* d=n deletes the newest image carrying the number; d=N frees its
 * data. */
static void test_delete_by_number(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t red[4] = { 255, 0, 0, 255 };
    uint8_t green[4] = { 0, 255, 0, 255 };
    char b64[64];
    char seq[256];
    b64_encode(red, sizeof(red), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=T,f=32,s=1,v=1,I=13;%s\x1b\\", b64);
    feed(vt, seq);
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=T,f=32,s=1,v=1,I=13;%s\x1b\\", b64);
    feed(vt, seq);

    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 2);

    /* d=n removes the NEWEST image's placements; the older one stays. */
    feed(vt, "\x1b_Ga=d,d=n,I=13\x1b\\");
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 2);
    ASSERT_EQ(pls[0].image_handle, imgs[0].handle); /* the red one */

    /* d=N frees the newest image's data. */
    feed(vt, "\x1b_Ga=d,d=N,I=13\x1b\\");
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].rgba[0], 255); /* red survives */

    cfr_free(vt);
}

/* A delete command aborts a chunked upload in flight (kitty: "the
 * partial upload must be aborted"). */
static void test_delete_aborts_chunked_upload(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[16] = { 255, 0, 0, 255, 255, 0, 0, 255,
                         255, 0, 0, 255, 255, 0, 0, 255 };
    char full[64];
    b64_encode(rgba, sizeof(rgba), full);
    size_t half = strlen(full) / 2;
    char first[64], second[64];
    memcpy(first, full, half);
    first[half] = '\0';
    strcpy(second, full + half);

    char seq[512];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=7,m=1;%s\x1b\\", first);
    feed(vt, seq);

    /* The delete aborts the upload before its final chunk arrives. */
    feed(vt, "\x1b_Ga=d,d=a\x1b\\");

    snprintf(seq, sizeof(seq), "\x1b_Gm=0;%s\x1b\\", second);
    feed(vt, seq);

    /* The aborted upload never completes into an image. */
    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);

    cfr_free(vt);
}

/* Deleting a placement goes through the store's removal, which damages
 * the placement's rows: the host repaints only what the damage
 * reports, so a silent deletion leaves the image on screen. */
static void test_delete_placement_reports_damage(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* Park the cursor on row 5 and place there. */
    feed(vt, "\x1b[6;1H");
    feed(vt, "\x1b_Ga=p,i=7,p=99,U=1\x1b\\");

    cfr_damage_flush(vt);
    g_damage_calls = 0;
    g_image_calls = 0;

    feed(vt, "\x1b_Ga=d,d=i,i=7,p=99\x1b\\");
    cfr_damage_flush(vt);

    /* Row 5 (the placement's row) must be dirty on the IMAGE channel, and
     * the placement must be gone. Removing an image touches no grid cell. */
    ASSERT_TRUE(g_image_calls > 0);
    ASSERT_TRUE(g_image_min_row <= 5);
    ASSERT_TRUE(g_image_max_row >= 5);
    ASSERT_EQ(g_damage_calls, 0);
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);

    cfr_free(vt);
}

/* Two terminals uploading chunked kitty images interleaved must not
 * corrupt each other: the accumulator is per-terminal state. The old
 * file-static accumulator shared one buffer across every terminal in
 * the process, so the second terminal's m=1 continued the first
 * terminal's upload. */
static void test_chunked_upload_is_per_terminal(void)
{
    CfrTerm *a = make_term(24, 80);
    CfrTerm *b = make_term(24, 80);

    uint8_t red[16] = { 255, 0, 0, 255, 255, 0, 0, 255,
                        255, 0, 0, 255, 255, 0, 0, 255 };
    uint8_t green[16] = { 0, 255, 0, 255, 0, 255, 0, 255,
                          0, 255, 0, 255, 0, 255, 0, 255 };
    char r64[64], g64[64];
    b64_encode(red, sizeof(red), r64);
    b64_encode(green, sizeof(green), g64);

    char seq[512];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=2,v=2,i=1,m=1;%s\x1b\\", r64);
    feed(a, seq);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=2,v=2,i=1,m=1;%s\x1b\\", g64);
    feed(b, seq);
    feed(a, "\x1b_Gm=0\x1b\\");
    feed(b, "\x1b_Gm=0\x1b\\");

    /* Each terminal got its own image with its own pixels. */
    int na = 0, nb = 0;
    const CfrImage *ia = cfr_get_images(a, &na);
    const CfrImage *ib = cfr_get_images(b, &nb);
    ASSERT_NOT_NULL(ia);
    ASSERT_NOT_NULL(ib);
    ASSERT_EQ(na, 1);
    ASSERT_EQ(nb, 1);
    ASSERT_EQ(ia[0].rgba[0], 255); /* a: red */
    ASSERT_EQ(ia[0].rgba[1], 0);
    ASSERT_EQ(ib[0].rgba[1], 255); /* b: green */
    ASSERT_EQ(ib[0].rgba[0], 0);

    cfr_free(a);
    cfr_free(b);
}

/* --------------------------------------------------------------- */
/* 10. Outbound response uses the OSC 5556 carrier on Windows      */
/* --------------------------------------------------------------- */

static void test_outbound_carrier(void)
{
    CfrTerm *vt = make_term(24, 80);

    feed(vt, "\x1b_Ga=q,i=1\x1b\\");

#ifdef _WIN32
    /* On Windows responses must leave via OSC 5556 (raw G payload),
     * because ConPTY strips outbound APC (ESC _ ... ESC \) too. */
    ASSERT_TRUE(g_output_len > 0);
    ASSERT_TRUE(strstr(g_output, "\x1b]5556;G") != NULL);
    ASSERT_TRUE(strstr(g_output, "OK") != NULL);
#else
    /* On POSIX responses use APC form. */
    ASSERT_TRUE(g_output_len > 0);
    ASSERT_TRUE(strstr(g_output, "\x1b_G") != NULL);
    ASSERT_TRUE(strstr(g_output, "OK") != NULL);
#endif

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 10. Chunked transmit (m=1 accumulate, m=0 final)               */
/* --------------------------------------------------------------- */

static void test_chunked_transmit(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* 2x2 RGBA red — 16 bytes. Split into two base64 halves. */
    uint8_t rgba[16] = { 255, 0, 0, 255, 255, 0, 0, 255,
                         255, 0, 0, 255, 255, 0, 0, 255 };
    char full[64];
    b64_encode(rgba, sizeof(rgba), full);
    size_t half = strlen(full) / 2;
    /* Split into two chunks (pad independently is messy; here we just
     * send the whole payload as a single chunk the simple way, but split
     * at the character level across two m=1 messages). */
    char first[64], second[64];
    memcpy(first, full, half);
    first[half] = '\0';
    strcpy(second, full + half);

    char seq[512];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=1,m=1;%s\x1b\\", first);
    feed(vt, seq);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=1,m=0;%s\x1b\\", second);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].source, IMG_SRC_KITTY);
    ASSERT_EQ(imgs[0].width_px, 2);
    ASSERT_EQ(imgs[0].rgba[0], 255);
    ASSERT_EQ(imgs[0].rgba[3], 255);

    cfr_free(vt);
}

/* Chunked transmit where continuation chunks omit the action key
 * (the form chafa emits: "Gm=1;..." with no a=). These must be routed
 * to transmit, not rejected as unknown actions. The final m=0 chunk
 * must also inherit the original action (a=T) so placement happens. */
static void test_chunked_transmit_no_action(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[16] = { 255, 0, 0, 255, 255, 0, 0, 255,
                         255, 0, 0, 255, 255, 0, 0, 255 };
    char full[64];
    b64_encode(rgba, sizeof(rgba), full);
    size_t half = strlen(full) / 2;
    char first[64], second[64];
    memcpy(first, full, half);
    first[half] = '\0';
    strcpy(second, full + half);

    char seq[512];
    g_output_len = 0;
    g_output[0] = '\0';
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=2,v=2,i=1,m=1;%s\x1b\\", first);
    feed(vt, seq);
    snprintf(seq, sizeof(seq),
             "\x1b_Gm=1;%s\x1b\\", second);
    feed(vt, seq);
    snprintf(seq, sizeof(seq), "\x1b_Gm=0\x1b\\");
    feed(vt, seq);

    /* No unknown-action errors should have been emitted. */
    ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].source, IMG_SRC_KITTY);
    ASSERT_EQ(imgs[0].width_px, 2);
    ASSERT_EQ(imgs[0].rgba[0], 255);
    ASSERT_EQ(imgs[0].rgba[3], 255);

    /* Placement created at cursor (a=T places at cursor). */
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ((long long)pls[0].image_id, 1);

    cfr_free(vt);
}

/* Chunked transmit where the first chunk carries only control data
 * and no payload at all — the exact form chafa emits for the first
 * message: "ESC _ G a=T,f=32,s=W,v=H,c=..,r=..,m=1,q=2 ESC \" (no
 * ';'). This used to crash: cfr_buf_append() with n=0 leaves the
 * accumulator NULL and the NUL-terminate wrote through it. */
static void test_chunked_transmit_control_only_first(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 0, 255, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);

    char seq[512];
    /* First chunk: control data only, m=1, no ';' and no payload. */
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=3,c=1,r=1,m=1,q=2\x1b\\");
    feed(vt, seq);
    /* Continuation chunk with the full payload. */
    snprintf(seq, sizeof(seq), "\x1b_Gm=1;%s\x1b\\", b64);
    feed(vt, seq);
    /* Final chunk: control only, no payload (chafa's m=0 form). */
    snprintf(seq, sizeof(seq), "\x1b_Gm=0\x1b\\");
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].source, IMG_SRC_KITTY);
    ASSERT_EQ(imgs[0].width_px, 1);
    ASSERT_EQ(imgs[0].rgba[1], 255);
    ASSERT_EQ(imgs[0].rgba[3], 255);

    /* a=T places at the cursor. */
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ((long long)pls[0].image_id, 3);

    cfr_free(vt);
}

/* Chunked transmit whose accumulated payload lands exactly on a
 * capacity boundary. The accumulator doubles from 256 and always keeps
 * one spare byte for the NUL terminator, so after an append of a chunk
 * that fills the capacity exactly (256 or 4096 bytes) *len + 1 must
 * still fit inside *cap. Sized for the data alone, the terminator is the
 * first byte past the allocation — portty's diagnostics report ships
 * its logo in 4096-byte APC chunks, which is that case. */
static void test_chunked_transmit_capacity_boundary(void)
{
    const size_t chunk_sizes[] = { 256, 4096 };

    for (size_t cs = 0; cs < sizeof(chunk_sizes) / sizeof(chunk_sizes[0]); cs++) {
        size_t chunk = chunk_sizes[cs];
        CfrTerm *vt = make_term(24, 80);

        /* 32x32 RGBA → 4096 raw bytes → 5464 base64 chars, enough to
         * need several 4096-byte chunks. */
        const int dim = 32;
        uint8_t *rgba = make_rgba(dim, dim, 10, 20, 30, 255);
        char *b64 = malloc((size_t)dim * (size_t)dim * 4 * 2);
        ASSERT_NOT_NULL(b64);
        b64_encode(rgba, (size_t)dim * (size_t)dim * 4, b64);
        size_t b64_len = strlen(b64);
        ASSERT_TRUE(b64_len > chunk);

        char *seq = malloc(b64_len + 256);
        ASSERT_NOT_NULL(seq);

        /* First chunk carries the metadata. */
        int hdr = snprintf(seq, b64_len + 256,
                           "\x1b_Ga=T,f=32,s=%d,v=%d,i=9,c=4,r=4,m=1;",
                           dim, dim);
        memcpy(seq + hdr, b64, chunk);
        seq[hdr + (int)chunk] = '\0';
        strcat(seq, "\x1b\\");
        feed(vt, seq);

        size_t off = chunk;
        while (b64_len - off > chunk) {
            snprintf(seq, b64_len + 256, "\x1b_Gm=1;");
            size_t n = strlen(seq);
            memcpy(seq + n, b64 + off, chunk);
            seq[n + chunk] = '\0';
            strcat(seq, "\x1b\\");
            feed(vt, seq);
            off += chunk;
        }

        /* Final chunk completes the transfer. */
        snprintf(seq, b64_len + 256, "\x1b_Gm=0;");
        size_t n = strlen(seq);
        memcpy(seq + n, b64 + off, b64_len - off);
        seq[n + (b64_len - off)] = '\0';
        strcat(seq, "\x1b\\");
        feed(vt, seq);

        int count = 0;
        const CfrImage *imgs = cfr_get_images(vt, &count);
        ASSERT_NOT_NULL(imgs);
        ASSERT_EQ(count, 1);
        ASSERT_EQ(imgs[0].width_px, dim);
        ASSERT_EQ(imgs[0].height_px, dim);
        ASSERT_EQ(imgs[0].rgba[0], 10);
        ASSERT_EQ(imgs[0].rgba[1], 20);
        ASSERT_EQ(imgs[0].rgba[2], 30);
        ASSERT_EQ(imgs[0].rgba[3], 255);
        ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);

        free(seq);
        free(b64);
        free(rgba);
        cfr_free(vt);
    }
}

/* --------------------------------------------------------------- */
/* 11. Animation: a=a control (sets current frame) + a=f frame data */
/* --------------------------------------------------------------- */

static void test_animate_put_frame(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* a=f stores a frame; it does not change what is displayed until
     * a=a,c= makes it current (kitty's rule). */
    uint8_t frame2[4] = { 0, 255, 0, 255 };
    b64_encode(frame2, sizeof(frame2), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=f,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ((long long)imgs[0].id, 7);
    ASSERT_EQ(imgs[0].rgba[0], 255); /* the root frame still shows */

    /* a=a,c=2 makes the stored frame current. */
    feed(vt, "\x1b_Ga=a,i=7,c=2\x1b\\");
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].rgba[1], 255);
    ASSERT_EQ(imgs[0].rgba[0], 0);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 12. zlib-compressed transfer (o=z)                             */
/* --------------------------------------------------------------- */

static void test_zlib_transmit(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* 2x2 red RGBA zlib-compressed (789c fbcfc0f0ff3f12060043cc07f9) */
    const char *b64 = "eJz7z8Dw/z8SBgBDzAf5";
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=1,o=z;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].width_px, 2);
    ASSERT_EQ(imgs[0].height_px, 2);
    ASSERT_EQ(imgs[0].rgba[0], 255);
    ASSERT_EQ(imgs[0].rgba[3], 255);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 13. Compose (a=c) and other advanced actions accepted w/o error */
/* --------------------------------------------------------------- */

static void test_compose_accepted(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* A 2x2 red image and a green frame 2. */
    uint8_t rgba[2 * 2 * 4];
    for (int i = 0; i < 4; i++) {
        rgba[i * 4 + 0] = 255;
        rgba[i * 4 + 1] = 0;
        rgba[i * 4 + 2] = 0;
        rgba[i * 4 + 3] = 255;
    }
    char b64[128];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[512];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=1;%s\x1b\\", b64);
    feed(vt, seq);
    uint8_t green[2 * 2 * 4];
    for (int i = 0; i < 4; i++) {
        green[i * 4 + 0] = 0;
        green[i * 4 + 1] = 255;
        green[i * 4 + 2] = 0;
        green[i * 4 + 3] = 255;
    }
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=f,f=32,s=2,v=2,i=1;%s\x1b\\", b64);
    feed(vt, seq);

    /* C=1 overwrite: frame 2's pixels land on the root. */
    g_output_len = 0;
    feed(vt, "\x1b_Ga=c,i=1,r=2,c=1,C=1\x1b\\");
    ASSERT_TRUE(strstr(g_output, "OK") != NULL);
    ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].rgba[1], 255); /* green now */

    /* Out-of-bounds rect is EINVAL. */
    g_output_len = 0;
    feed(vt, "\x1b_Ga=c,i=1,r=2,c=1,w=3,h=1\x1b\\");
    ASSERT_TRUE(strstr(g_output, "EINVAL") != NULL);

    /* Same frame with overlapping rects is EINVAL. */
    g_output_len = 0;
    feed(vt, "\x1b_Ga=c,i=1,r=2,c=2,x=1,y=1,X=0,Y=0,w=2,h=2\x1b\\");
    ASSERT_TRUE(strstr(g_output, "EINVAL") != NULL);

    /* An unknown frame is ENOENT. */
    g_output_len = 0;
    feed(vt, "\x1b_Ga=c,i=1,r=9,c=1\x1b\\");
    ASSERT_TRUE(strstr(g_output, "ENOENT") != NULL);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 14. Transmit-and-place (a=T) stores image and places at cursor  */
/* --------------------------------------------------------------- */

static void test_transmit_and_place(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* Image stored */
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ((long long)imgs[0].id, 7);

    /* Placement created at cursor (0,0) */
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ((long long)pls[0].image_id, 7);
    ASSERT_EQ(pls[0].col, 0);
    ASSERT_EQ(pls[0].row, 0);

    /* Cursor after the placement: kitty's rule is col += cols,
     * row += rows - 1. A 1x1 image leaves the cursor on its own
     * row, one column right. */
    ASSERT_EQ(vt->cursor.row, 0);
    ASSERT_EQ(vt->cursor.col, 1);

    cfr_free(vt);
}

/* 14b. a=T with c=/r= display size */
static void test_transmit_and_place_cursor_advance(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7,c=3,r=2;%s\x1b\\", b64);
    feed(vt, seq);

    /* c=3,r=2 set the display size to 3x2 cells; the cursor advance
     * is by the placement size: col += 3, row += 2 - 1. */
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ(pls[0].cols, 3);
    ASSERT_EQ(pls[0].rows, 2);
    ASSERT_EQ(vt->cursor.col, 3);
    ASSERT_EQ(vt->cursor.row, 1);

    cfr_free(vt);
}

/* 14c. a=T display-size keys survive a chunked upload */
static void test_transmit_chunked_keeps_display_size(void)
{
    CfrTerm *vt = make_term(30, 130);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);

    /* chafa's form: first chunk carries the control data (with the
     * display size), the final m=0 chunk carries only m=. */
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,c=99,r=29,m=1,q=2\x1b\\");
    feed(vt, seq);
    snprintf(seq, sizeof(seq),
             "\x1b_Gm=1;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b_Gm=0\x1b\\");

    /* The placement kept the first chunk's 99x29 display size. */
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ(pls[0].cols, 99);
    ASSERT_EQ(pls[0].rows, 29);
    /* Kitty cursor rule: col 0 + 99 = 99 (no wrap), row 0 + 29 - 1. */
    ASSERT_EQ(vt->cursor.col, 99);
    ASSERT_EQ(vt->cursor.row, 28);

    cfr_free(vt);
}

/* 14d. C=1 leaves the cursor where it is */
static void test_transmit_no_cursor_move(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* Park the cursor away from the origin. */
    feed(vt, "\x1b[5;10H");

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7,C=1;%s\x1b\\", b64);
    feed(vt, seq);

    /* Placement created at (4,9), cursor untouched. */
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ(pls[0].row, 4);
    ASSERT_EQ(pls[0].col, 9);
    ASSERT_EQ(vt->cursor.row, 4);
    ASSERT_EQ(vt->cursor.col, 9);

    cfr_free(vt);
}

/* 14d-2. C=1 and z= survive a CHUNKED a=T: the continuation chunks
 * carry no control keys, so the placement must be built from the
 * FIRST chunk's stash — including its has_ flags. Dropping the flag
 * (but keeping the value) made the cursor advance by rows-1 anyway,
 * which showed up as ~image-height blank rows below every chunked
 * image (nacre's images are always chunked: > 3 KiB payloads). */
static void test_chunked_transmit_no_cursor_move(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* Park the cursor away from the origin. */
    feed(vt, "\x1b[5;10H");

    uint8_t rgba[16] = { 255, 0, 0, 255, 255, 0, 0, 255,
                         255, 0, 0, 255, 255, 0, 0, 255 };
    char full[64];
    b64_encode(rgba, sizeof(rgba), full);
    size_t half = strlen(full) / 2;
    char first[64], second[64];
    memcpy(first, full, half);
    first[half] = '\0';
    strcpy(second, full + half);

    char seq[512];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=2,v=2,i=7,C=1,z=3,m=1;%s\x1b\\", first);
    feed(vt, seq);
    snprintf(seq, sizeof(seq), "\x1b_Gm=1;%s\x1b\\", second);
    feed(vt, seq);
    snprintf(seq, sizeof(seq), "\x1b_Gm=0\x1b\\");
    feed(vt, seq);

    /* Placement created at (4,9), cursor untouched, z-order kept. */
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ(pls[0].row, 4);
    ASSERT_EQ(pls[0].col, 9);
    ASSERT_EQ(pls[0].z_index, 3);
    ASSERT_EQ(vt->cursor.row, 4);
    ASSERT_EQ(vt->cursor.col, 9);

    cfr_free(vt);
}

/* 14e. The cursor advance uses rows - 1, so a near-full-height image
 * leaves the cursor one row above the bottom and a trailing newline
 * moves to the bottom-left without scrolling the grid.
 * Regression test for chafa --align mid,mid rendering, where the
 * old rows-count advance hit the bottom margin early and the
 * trailing newline scrolled the image up, clipping its top and
 * leaving two blank rows. */
static void test_transmit_full_width_no_extra_scroll(void)
{
    CfrTerm *vt = make_term(30, 130);

    /* chafa's shape: cursor parked at col 15 by leading spaces, then a
     * 99x29 display-size transmit. */
    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    feed(vt, "\x1b[1;16H"); /* park the cursor at col 15 like chafa's spaces */
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,c=99,r=29,m=1,q=2\x1b\\");
    feed(vt, seq);
    snprintf(seq, sizeof(seq),
             "\x1b_Gm=1;%s\x1b\\", b64);
    feed(vt, seq);
    feed(vt, "\x1b_Gm=0\x1b\\");

    /* col 15 + 99 = 114 (no wrap), row 0 + 29 - 1 = 28. */
    ASSERT_EQ(vt->cursor.row, 28);
    ASSERT_EQ(vt->cursor.col, 114);

    /* The trailing \r\n clients print after the image moves to the
     * bottom-left without scrolling: the image stays at row 0. */
    feed(vt, "\r\n");
    ASSERT_EQ(vt->cursor.row, 29);
    ASSERT_EQ(vt->cursor.col, 0);
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ(pls[0].row, 0);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 14b. Oversized a=T must not spin at the bottom scroll margin      */
/* --------------------------------------------------------------- */

/* An a=T whose display size exceeds the remaining screen rows must
 * scroll the grid and stop. cfr_scroll_up moves rows but leaves
 * cursor.row on the bottom margin, so the cursor-advance loop may only
 * iterate while it makes progress; a loop that waits for cursor.row to
 * reach a target below the margin never terminates and pushes one
 * scrollback line per iteration until memory or the user gives out. */
static void test_transmit_taller_than_screen_no_spin(void)
{
    CfrTerm *vt = make_term(10, 40);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    /* 1x1 image displayed as 20 rows x 10 cols on a 10-row terminal. */
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,c=10,r=20,q=2;%s\x1b\\", b64);
    /* A regression turns this feed into an infinite scroll loop; bound
     * it so the suite aborts instead of hanging. */
    watchdog_arm();
    feed(vt, seq);
    watchdog_disarm();

    /* The 20-row advance ends 10 rows below the bottom margin: the
     * grid scrolls 10 times with the cursor pinned there, the cursor
     * parks on the bottom row, and the image anchor lifts to
     * abs_line - scrolls. */
    ASSERT_EQ(vt->cursor.row, vt->rows - 1);
    ASSERT_EQ(cfr_get_scrollback_lines(vt), 20 - vt->rows);
    ASSERT_EQ(cfr_get_scrollback_lines(vt), 10);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].row, -(20 - vt->rows));

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 15. Id-less transmit always creates a new image                  */
/* --------------------------------------------------------------- */

/* The kitty spec allows multiple images with id=0 to coexist: a
 * transmit without an i= key must never reuse or replace a previous
 * id-less image. Regression test for chafa --clear slideshows, where
 * a second a=T without i= replaced the first image's pixels in place
 * and rendered the new image stretched inside the old placement while
 * also adding a second, correct placement. */
static void test_transmit_no_id_creates_new_image(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba1[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba1, sizeof(rgba1), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1;%s\x1b\\", b64);
    feed(vt, seq);

    uint8_t rgba2[4] = { 0, 255, 0, 255 };
    b64_encode(rgba2, sizeof(rgba2), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1;%s\x1b\\", b64);
    feed(vt, seq);

    /* Two distinct images, each with its own pixels. */
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 2);
    ASSERT_TRUE(imgs[0].id != imgs[1].id);
    ASSERT_EQ(imgs[0].rgba[0], 255); /* first image kept its pixels */
    ASSERT_EQ(imgs[0].rgba[1], 0);
    ASSERT_EQ(imgs[1].rgba[1], 255); /* second image has its own */

    /* Two placements, each referencing its own image. */
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(pc, 2);
    ASSERT_EQ(pls[0].image_id, imgs[0].id);
    ASSERT_EQ(pls[1].image_id, imgs[1].id);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 15b. Re-transmitting an explicit id deletes the old placements    */
/* --------------------------------------------------------------- */

/* Kitty spec: "When re-transmitting image data for a specific id, the
 * existing image and all its placements must be deleted. The new data
 * replaces the old image data but is not actually displayed until a
 * placement for it is created." */
static void test_retransmit_id_drops_placements(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* Image + placement created. */
    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    /* Re-transmit the same id with a=t (no place): image replaced,
     * old placement dropped, no new placement created. */
    uint8_t rgba2[4] = { 0, 255, 0, 255 };
    b64_encode(rgba2, sizeof(rgba2), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    ASSERT_EQ((long long)imgs[0].id, 7);
    ASSERT_EQ(imgs[0].rgba[1], 255); /* new pixels */
    pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0); /* old placement deleted */

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 15bb. Re-transmitting an id bumps the image version               */
/* --------------------------------------------------------------- */

/* Hosts cache textures keyed on (id, version): the version must change
 * whenever the pixels at an id change, even though a re-transmit
 * deletes the image record and stores a fresh one under the same id —
 * otherwise the host keeps serving the previous image's pixels. */
static void test_retransmit_id_bumps_version(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba1[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba1, sizeof(rgba1), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    uint32_t v0 = imgs[0].version;

    /* Same id, same dimensions, new pixels. */
    uint8_t rgba2[4] = { 0, 255, 0, 255 };
    b64_encode(rgba2, sizeof(rgba2), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    ASSERT_TRUE(imgs[0].version > v0); /* host cache must re-upload */
    ASSERT_EQ(imgs[0].rgba[1], 255);   /* new pixels */

    /* Once more: versions must never repeat for an id whose pixels
     * changed. */
    uint32_t v1 = imgs[0].version;
    b64_encode(rgba1, sizeof(rgba1), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    ASSERT_TRUE(imgs[0].version > v1);
    ASSERT_EQ(imgs[0].rgba[0], 255);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 15c. a=f animation frame keeps placements                        */
/* --------------------------------------------------------------- */

/* Unlike a=t/T re-transmit, an a=f frame only replaces pixels; the
 * existing placements must survive and now show the new frame. */
static void test_frame_keeps_placements(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* a=f stores a frame; the placements stay alive and keep showing
     * the root image until the frame becomes current. */
    uint8_t frame2[4] = { 0, 255, 0, 255 };
    b64_encode(frame2, sizeof(frame2), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=f,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    ASSERT_EQ((long long)imgs[0].id, 7);
    ASSERT_EQ(imgs[0].rgba[0], 255); /* root still shows */

    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1); /* placement survived */
    ASSERT_EQ(pls[0].image_id, 7);

    /* Switching the frame bumps the version and damages the placement's
     * rows on the IMAGE channel; the grid is untouched and the placement
     * itself survives. */
    uint32_t v0 = imgs[0].version;
    cfr_damage_flush(vt);
    g_damage_calls = 0;
    g_image_calls = 0;
    feed(vt, "\x1b_Ga=a,i=7,c=2\x1b\\");
    cfr_damage_flush(vt);
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].rgba[1], 255); /* the frame shows now */
    ASSERT_TRUE(imgs[0].version > v0);
    ASSERT_TRUE(g_image_calls > 0);
    ASSERT_EQ(g_damage_calls, 0); /* a frame switch never dirties the grid */
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    cfr_free(vt);
}

/* A partial-rect frame composes onto its base: c=1 names the root
 * frame as the base, so the stored frame is root pixels plus the rect. */
static void test_frame_rect_composes_onto_base(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* A 2x2 image: red top-left, red elsewhere (uniform red). */
    uint8_t rgba[2 * 2 * 4];
    for (int i = 0; i < 4; i++) {
        rgba[i * 4 + 0] = 255;
        rgba[i * 4 + 1] = 0;
        rgba[i * 4 + 2] = 0;
        rgba[i * 4 + 3] = 255;
    }
    char b64[128];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[512];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* A 1x1 green rect at (1,1) composed onto the root base. */
    uint8_t green[4] = { 0, 255, 0, 255 };
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=f,f=32,s=1,v=1,x=1,y=1,c=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* Frame 2 = the root with a green bottom-right pixel. */
    CfrImgStore *store = cfr_img_get_store(vt);
    ASSERT_NOT_NULL(store);
    ASSERT_EQ(store->imgs[0].frame_count, 1);
    const CfrFrame *f = &store->imgs[0].frames[0];
    ASSERT_EQ(f->rgba[0], 255);         /* untouched top-left */
    ASSERT_EQ(f->rgba[4 * 3 + 1], 255); /* green at (1,1) */

    /* Showing it replaces the root pixels. */
    feed(vt, "\x1b_Ga=a,i=7,c=2\x1b\\");
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].rgba[4 * 3 + 1], 255);
    ASSERT_EQ(imgs[0].rgba[4 * 3 + 0], 0);

    cfr_free(vt);
}

/* The playback clock: s=3 runs, v=1 loops forever, each tick steps one
 * frame after its gap elapses. */
static void test_animate_playback_clock(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t red[4] = { 255, 0, 0, 255 };
    uint8_t green[4] = { 0, 255, 0, 255 };
    char b64[64];
    char seq[256];
    b64_encode(red, sizeof(red), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);
    /* Frame 2: green, gap 50 ms. */
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=f,f=32,s=1,v=1,z=50,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    feed(vt, "\x1b_Ga=a,i=7,s=3,v=1\x1b\\");

    /* The playing count reports the running clock (side-effect-free, so
     * hosts can call it every loop pass for the pacing decision). */
    ASSERT_EQ(cfr_kitty_playing_count(vt), 1);

    /* The first tick starts playback: root (gap 0) → frame 2. */
    ASSERT_TRUE(cfr_kitty_tick(vt, 1000));
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].rgba[1], 255); /* green shows */

    /* Before the gap elapses, nothing moves. */
    cfr_kitty_tick(vt, 1000 + 49 * 1000);
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].rgba[1], 255);

    /* After it: frame 2's gap ran out, the clock wraps to the root. */
    cfr_kitty_tick(vt, 1000 + 50 * 1000);
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].rgba[0], 255); /* red root shows */
    ASSERT_EQ(imgs[0].rgba[1], 0);

    /* The animation keeps playing (infinite loop). */
    ASSERT_TRUE(cfr_kitty_tick(vt, 1000 + 50 * 1000));

    cfr_free(vt);
}

/* s=1 stops playback; s=2 (loading) parks at the last frame until more
 * frames arrive; a gapless frame is skipped over without waiting. */
static void test_animate_stop_loading_gapless(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t red[4] = { 255, 0, 0, 255 };
    uint8_t green[4] = { 0, 255, 0, 255 };
    uint8_t blue[4] = { 0, 0, 255, 255 };
    char b64[64];
    char seq[256];
    b64_encode(red, sizeof(red), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=f,f=32,s=1,v=1,z=-1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    /* Loading mode: the gapless frame is skipped, then the clock parks
     * at the end and waits. */
    feed(vt, "\x1b_Ga=a,i=7,s=2\x1b\\");
    ASSERT_EQ(cfr_kitty_playing_count(vt), 1);
    ASSERT_TRUE(cfr_kitty_tick(vt, 0));
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].rgba[1], 255);       /* the gapless frame showed */
    ASSERT_TRUE(cfr_kitty_tick(vt, 1000)); /* parked: nothing more */

    /* A new frame resumes a parked loading animation. */
    b64_encode(blue, sizeof(blue), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=f,f=32,s=1,v=1,z=40,i=7;%s\x1b\\", b64);
    feed(vt, seq);
    ASSERT_TRUE(cfr_kitty_tick(vt, 2000));
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].rgba[2], 255); /* blue shows */

    /* s=1 stops the clock: nothing plays anymore. */
    feed(vt, "\x1b_Ga=a,i=7,s=1\x1b\\");
    ASSERT_EQ(cfr_kitty_playing_count(vt), 0);
    ASSERT_TRUE(!cfr_kitty_tick(vt, 2000 + 40 * 1000 + 1));
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(imgs[0].rgba[2], 255); /* still blue */

    cfr_free(vt);
}

/* d=f deletes frames: r= names the frame, no r= clears them all. */
static void test_delete_frames(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t red[4] = { 255, 0, 0, 255 };
    uint8_t green[4] = { 0, 255, 0, 255 };
    uint8_t blue[4] = { 0, 0, 255, 255 };
    char b64[64];
    char seq[256];
    b64_encode(red, sizeof(red), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=f,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);
    b64_encode(blue, sizeof(blue), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=f,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    CfrImgStore *store = cfr_img_get_store(vt);
    ASSERT_EQ(store->imgs[0].frame_count, 2);

    /* Delete frame 2 by number; frame 3 slides into its slot. */
    feed(vt, "\x1b_Ga=d,d=f,r=2,i=7\x1b\\");
    ASSERT_EQ(store->imgs[0].frame_count, 1);
    ASSERT_EQ(store->imgs[0].frames[0].rgba[2], 255); /* the blue one */

    /* Bare d=f clears every extra frame. */
    feed(vt, "\x1b_Ga=d,d=f,i=7\x1b\\");
    ASSERT_EQ(store->imgs[0].frame_count, 0);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 16. ED (clear screen) clears kitty images                       */
/* --------------------------------------------------------------- */

/* The kitty spec: "The clear screen escape code (usually ESC[2J)
 * should also clear all images." The image store is shared by sixel,
 * kitty and iTerm2, so the gate must be the store (vt->images), not
 * the lazily-created sixel decoder state (vt->sixel) — a session that
 * only ever used kitty graphics has vt->sixel == NULL, and chafa's
 * --clear (ESC[2J) silently left the previous image on screen. */
static void test_clear_on_ed_kitty_only(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);

    /* No sixel DCS was ever parsed, so vt->sixel is NULL — the clear
     * must still drop the kitty image and its placement. */
    feed(vt, "\x1b[2J");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 16b. Scrolling culls kitty-only images into scrollback         */
/* --------------------------------------------------------------- */

/* The scroll-cull gate had the same vt->sixel bug: with only kitty
 * graphics in use, images never entered scrollback bookkeeping and
 * kept rendering at stale rows once they scrolled off. */
static void test_scroll_culls_kitty_only(void)
{
    CfrTerm *vt = make_term(4, 20);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1;%s\x1b\\", b64);
    feed(vt, seq);

    int n = -1;
    const CfrImage *imgs = cfr_get_images(vt, &n);
    ASSERT_EQ(n, 1);
    ASSERT_EQ(imgs[0].row, 0);

    /* Scroll the image off the top of a 4-row screen. */
    feed(vt, "\x1b[4;1H");
    feed(vt, "\n\n\n\n\n");

    /* sixel_abs_top advanced by 5 even though no sixel was parsed;
     * the kitty image's row must track into scrollback. */
    imgs = cfr_get_images(vt, &n);
    ASSERT_EQ(n, 1);
    ASSERT_TRUE(imgs[0].row < 0);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 17. PNG (f=100) carries its size — s/v are not required         */
/* --------------------------------------------------------------- */

/* A 2x2 RGBA PNG (r=128, g=64, b=32, a=128), base64-encoded. */
static const char *PNG_2X2_B64 =
    "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAYAAABytg0kAAAAEUlEQVR4nGNocFBoAGEGGAMAMdIFgRA3teIAAAAASUVORK5CYII=";

/* The protocol's PNG form is "ESC _ G f=100 ; <payload> ESC \": no s/v,
 * because the size is read from the PNG data itself, and its minimal
 * chunked sender puts only "a=T,f=100," on the first chunk. Requiring
 * the pair rejected both — silently, since q=2 suppresses the error
 * reply — so a spec-conformant client saw nothing placed where kitty
 * renders the image. */
static void test_png_transmit_without_dimensions(void)
{
    CfrTerm *vt = make_term(24, 80);

    char seq[512];
    snprintf(seq, sizeof(seq), "\x1b_Ga=T,f=100,i=7;%s\x1b\\", PNG_2X2_B64);
    feed(vt, seq);

    /* Valid without s/v: no EINVAL. */
    ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].source, IMG_SRC_KITTY);
    ASSERT_EQ(imgs[0].width_px, 2);
    ASSERT_EQ(imgs[0].height_px, 2);
    ASSERT_EQ(imgs[0].rgba[0], 128);
    ASSERT_EQ(imgs[0].rgba[3], 128);

    /* a=T placed it, sized from the decoded pixels (2x2 px in a 10x6
     * cell is one cell). */
    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ((long long)pls[0].image_id, 7);
    ASSERT_EQ(pls[0].cols, 1);
    ASSERT_EQ(pls[0].rows, 1);

    cfr_free(vt);
}

/* The same in the protocol's minimal chunked form: the control data
 * (here a=T,f=100) rides the first chunk only, continuations carry m=. */
static void test_png_chunked_without_dimensions(void)
{
    CfrTerm *vt = make_term(24, 80);

    size_t half = strlen(PNG_2X2_B64) / 2;
    char first[128], second[128];
    memcpy(first, PNG_2X2_B64, half);
    first[half] = '\0';
    strcpy(second, PNG_2X2_B64 + half);

    char seq[512];
    snprintf(seq, sizeof(seq), "\x1b_Ga=T,f=100,i=9,m=1;%s\x1b\\", first);
    feed(vt, seq);
    snprintf(seq, sizeof(seq), "\x1b_Gm=1;%s\x1b\\", second);
    feed(vt, seq);
    snprintf(seq, sizeof(seq), "\x1b_Gm=0\x1b\\");
    feed(vt, seq);

    ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].width_px, 2);
    ASSERT_EQ(imgs[0].height_px, 2);
    ASSERT_EQ(imgs[0].rgba[0], 128);

    int pc = 0;
    const CfrImagePlacement *pls = cfr_get_image_placements(vt, &pc);
    ASSERT_NOT_NULL(pls);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ((long long)pls[0].image_id, 9);

    cfr_free(vt);
}

/* The exemption is PNG's alone: a raw format's payload length is derived
 * from s/v, so an s/v-less f=32 transfer is still invalid. */
static void test_raw_transmit_still_needs_dimensions(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[256];
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,i=5;%s\x1b\\", b64);
    feed(vt, seq);

    ASSERT_TRUE(strstr(g_output, "EINVAL") != NULL);

    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* 17. The kitty rules: the image belongs to the client             */
/* --------------------------------------------------------------- */

/* A transmitted-but-unplaced kitty image is INVISIBLE: kitty's spec
 * says the other commands to erase text must have no effect on
 * graphics, and the screen-wide clear (ESC [ 2 J) clears the images
 * that are visible on the screen. The image was transmitted but never
 * placed, so it is not on the screen — and it must survive, together
 * with the bytes the client still has in its FIFO.
 *
 * The old engine decided the lifetime by asking "does this image
 * have a placement?" — so a transmitted-but-unplaced kitty image was
 * treated like a sixel and died with the screen. */
static void test_unplaced_image_survives_ed2(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=5;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0); /* transmitted, never placed */

    /* ESC [ 2 J — the image is not on the screen, so it survives. */
    feed(vt, "\x1b[2J");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    ASSERT_EQ((long long)cfr_get_images(vt, &count)[0].id, 5);

    /* A resize is not a delete either. */
    cfr_resize(vt, 30, 100);
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);

    cfr_free(vt);
}

/* A text erase does not touch the graphics: "The other commands to
 * erase text must have no effect on graphics." The kitty image and
 * its placement survive an erase of the rows they cover. */
static void test_erase_does_not_touch_kitty(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);

    /* Erase the display below the cursor (the image sits at row 0). */
    feed(vt, "\x1b[0J");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    /* Erase to the end of the line, and the whole display. */
    feed(vt, "\x1b[K");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    feed(vt, "\x1b[1J");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    cfr_free(vt);
}

/* The screen-wide clear IS sanctioned by kitty ("the clear screen
 * escape code should also clear all images") — and it clears the
 * images that are visible on the screen, with their placements. */
static void test_ed2_clears_the_visible_kitty_image(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);

    feed(vt, "\x1b[2J");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);

    cfr_free(vt);
}

/* A kitty placement that scrolled UP is still on the screen.
 *
 * kitty's rule for "the image is on the screen" is its row EXTENT:
 * the image is visible while its bottom edge is below the top of the
 * viewport (kitty/graphics.c clear_filter_func: start_row +
 * effective_num_rows > 0). A picture whose top row scrolled off the
 * top margin is still partly on the screen, so the screen-wide clear
 * must take it.
 *
 * chafa's slideshow hits this on every file: the picture fills the
 * view, the label line under it scrolls the screen by one, and the
 * next file's ESC [ 2 J must drop the stale picture — otherwise the
 * previous picture stays on screen and the slideshow piles up.
 *
 * The old engine tested only the placement's FIRST row, so a picture
 * that had scrolled one line up was treated as off-screen and
 * survived the clear. */
static void test_ed2_clears_the_kitty_image_that_scrolled_up(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* A full-height picture at row 0: r=24 rows, c=8 columns. */
    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=9,r=24,c=8;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    int pc = 0;
    const CfrImagePlacement *pl = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ(pl[0].row, 0);
    ASSERT_EQ(pl[0].rows, 24);

    /* The label line under the picture: the cursor sits on the bottom
     * margin (the placement advanced it there), so the line scrolls
     * the screen by one and the picture's top row moves to -1. */
    feed(vt, "\n");

    pl = cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1);
    ASSERT_EQ(pl[0].row, -1);

    /* The picture is still (partly) on the screen — the clear takes
     * it, and its placement with it. */
    feed(vt, "\x1b[2J");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);

    cfr_free(vt);
}

/* "Delete all images" is kitty's own id space: the sixels and the
 * Lottie animations are not kitty's to delete. */
static void test_delete_all_is_kitty_only(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* A kitty image, placed so d=a sees it. */
    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);

    /* A Lottie animation with the same id, in the same store. */
    CfrImgStore *store = cfr_img_get_store(vt);
    ASSERT_NOT_NULL(store);
    int lottie = cfr_img_add_object(vt, store, 1, 0, IMG_SRC_LOTTIE,
                                    NULL, NULL);
    ASSERT_TRUE(lottie >= 0);

    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);

    /* d=a removes the kitty placement only; the Lottie animation and
     * the kitty's soft-deleted data both survive. */
    feed(vt, "\x1b_Ga=d,d=a\x1b\\");
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);

    /* With a visible placement again, the uppercase form frees the
     * kitty data — not the Lottie. */
    feed(vt, "\x1b_Ga=p,i=1,U=1\x1b\\");
    feed(vt, "\x1b_Ga=d,d=A\x1b\\");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);
    ASSERT_TRUE(cfr_img_find_by_source_id(store, IMG_SRC_LOTTIE, 1,
                                          IMG_SCREEN_MAIN) >= 0);

    cfr_free(vt);
}

/* "Delete image by id" is scoped to kitty's id space as well: a
 * Lottie animation with the same number is a different image. */
static void test_delete_by_id_is_kitty_scoped(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);

    CfrImgStore *store = cfr_img_get_store(vt);
    int lottie = cfr_img_add_object(vt, store, 1, 0, IMG_SRC_LOTTIE,
                                    NULL, NULL);
    ASSERT_TRUE(lottie >= 0);

    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);

    /* d=i removes the kitty image's placements; both records stay (the
     * lowercase form keeps data). */
    feed(vt, "\x1b_Ga=d,d=i,i=1\x1b\\");
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);

    /* d=I frees the kitty image's data — and only that. */
    feed(vt, "\x1b_Ga=d,d=I,i=1\x1b\\");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);
    ASSERT_TRUE(cfr_img_find_by_source_id(store, IMG_SRC_LOTTIE, 1,
                                          IMG_SCREEN_MAIN) >= 0);

    cfr_free(vt);
}

/* A placement changes the screen, so it reports damage: the host
 * repaints only the rows coffer reports as damaged, and a placement
 * that reports nothing is a placement the host never draws (the
 * "blank space" the report saw). */
static void test_placement_reports_damage(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* Park the cursor at row 5 so the placement's rows are known. */
    feed(vt, "\x1b[6;1H");

    uint8_t rgba[4] = { 255, 0, 0, 255 };
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[128];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=T,f=32,s=1,v=1,i=7,c=2,r=3;%s\x1b\\", b64);

    cfr_damage_flush(vt);
    g_damage_calls = 0;
    g_image_calls = 0;
    feed(vt, seq);
    cfr_damage_flush(vt);

    /* The placement covers rows 5..7 — those rows must be dirty on the
     * IMAGE channel. (a=T also advances the cursor, which is legitimate
     * content damage; the frame-switch test pins the image-only case.) */
    ASSERT_TRUE(g_image_calls > 0);
    ASSERT_TRUE(g_image_min_row <= 5);
    ASSERT_TRUE(g_image_max_row >= 7);

    cfr_free(vt);
}

/* The two damage channels are disjoint: writing grid content reports
 * `damage` and never `image_damage`; the image tests above pin the reverse.
 * This is what lets the host skip the text grid on an animation tick. */
static void test_content_damage_is_not_image_damage(void)
{
    CfrTerm *vt = make_term(24, 80);

    cfr_damage_flush(vt);
    g_damage_calls = 0;
    g_image_calls = 0;

    feed(vt, "hello grid");
    cfr_damage_flush(vt);

    ASSERT_TRUE(g_damage_calls > 0);
    ASSERT_EQ(g_image_calls, 0);

    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* Per-screen graphics sets                                       */
/* --------------------------------------------------------------- */

/* kitty keeps a graphics set per screen buffer: a main-screen image
 * survives a visit to the alt screen (hidden while there) and an
 * alt-screen image goes when the alt screen is left. */
static void test_altscreen_images_are_per_screen(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t red[4] = { 255, 0, 0, 255 };
    uint8_t green[4] = { 0, 255, 0, 255 };
    char b64[64];
    char seq[128];

    /* Main screen: image i=1 (red), transmitted only. */
    b64_encode(red, sizeof(red), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].rgba[0], 255);

    /* Enter the alt screen: the main image is hidden, not destroyed. */
    feed(vt, "\x1b[?1049h");
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);
    ASSERT_NULL(imgs);

    /* The alt screen's id space is its own: i=1 here is a different
     * image, and it does not clobber the main one. */
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=32,s=1,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);
    imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].rgba[0], 0);
    ASSERT_EQ(imgs[0].rgba[1], 255);

    /* Leave: the alt image goes, the main image is back. */
    feed(vt, "\x1b[?1049l");
    imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].rgba[0], 255);
    ASSERT_EQ(imgs[0].rgba[1], 0);

    cfr_free(vt);
}

/* `d=a` and `d=i` are scoped to the screen they were sent on: an alt
 * screen session cannot delete the main screen's graphics. */
static void test_altscreen_delete_is_screen_scoped(void)
{
    CfrTerm *vt = make_term(24, 80);

    uint8_t red[4] = { 255, 0, 0, 255 };
    uint8_t green[4] = { 0, 255, 0, 255 };
    char b64[64];
    char seq[128];

    /* Main: i=5, placed so `d=a` has something to collect here too. */
    b64_encode(red, sizeof(red), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=T,f=32,s=1,v=1,i=5;%s\x1b\\", b64);
    feed(vt, seq);

    feed(vt, "\x1b[?1049h");
    b64_encode(green, sizeof(green), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=T,f=32,s=1,v=1,i=5;%s\x1b\\", b64);
    feed(vt, seq);

    /* Delete-all on the alt screen clears only the alt placements. */
    feed(vt, "\x1b_Ga=d,d=a\x1b\\");
    int pc = 0;
    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 0);
    int count = -1;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1); /* the alt image's data is soft-deleted */

    /* d=i also leaves the alt data alone; d=I frees it. */
    feed(vt, "\x1b_Ga=d,d=i,i=5\x1b\\");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 1);
    feed(vt, "\x1b_Ga=d,d=I,i=5\x1b\\");
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);

    /* The main screen's image and its placement survived the visit. */
    feed(vt, "\x1b[?1049l");
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ((long long)imgs[0].id, 5);
    ASSERT_EQ(imgs[0].rgba[0], 255);
    ASSERT_EQ(imgs[0].rgba[1], 0);

    cfr_get_image_placements(vt, &pc);
    ASSERT_EQ(pc, 1); /* the main placement survived too */

    cfr_free(vt);
}

/* Feed base64 text to the streaming decoder in chunks of `chunk` bytes. */
static bool decode_chunks(const uint8_t *in, size_t len, size_t chunk,
                          uint8_t *out, size_t *out_len)
{
    CfrBase64Dec st;
    cfr_base64_dec_init(&st);
    size_t o = 0;
    for (size_t pos = 0; pos < len;) {
        size_t n = len - pos < chunk ? len - pos : chunk;
        size_t bound = cfr_base64_dec_bound(&st, n);
        size_t w = cfr_base64_dec_feed(&st, in + pos, n, out + o);
        if (w > bound)
            return false;
        o += w;
        pos += n;
        if (st.failed)
            return false;
    }
    *out_len = o;
    return true;
}

static void test_base64_decoder_stream_and_split(void)
{
    uint8_t src[100];
    for (int i = 0; i < (int)sizeof(src); i++)
        src[i] = (uint8_t)(i * 37 + 11);
    char b64[256];
    b64_encode(src, sizeof(src), b64);
    size_t b64_len = strlen(b64);
    static const size_t chunks[] = { 1, 2, 3, 4, 5, 7, 16, 1000 };
    for (size_t ci = 0; ci < sizeof(chunks) / sizeof(chunks[0]); ci++) {
        uint8_t out[128];
        size_t o = 0;
        ASSERT_TRUE(decode_chunks((const uint8_t *)b64, b64_len, chunks[ci],
                                  out, &o));
        ASSERT_EQ(o, sizeof(src));
        ASSERT_TRUE(memcmp(out, src, sizeof(src)) == 0);
    }

    /* The bound tracks held characters as well as new ones. */
    CfrBase64Dec st;
    cfr_base64_dec_init(&st);
    uint8_t out[32];
    ASSERT_EQ(cfr_base64_dec_bound(&st, 3), 0);
    ASSERT_EQ(cfr_base64_dec_feed(&st, (const uint8_t *)"Q", 1, out), 0);
    ASSERT_EQ(cfr_base64_dec_bound(&st, 3), 3);
    ASSERT_EQ(cfr_base64_dec_feed(&st, (const uint8_t *)"UJD", 3, out), 3);
    ASSERT_EQ(out[0], 'A');
    ASSERT_EQ(out[1], 'B');
    ASSERT_EQ(out[2], 'C');
}

static void test_base64_decoder_whitespace_and_padding(void)
{
    static const struct
    {
        const char *in;
        uint8_t want[8];
        size_t n;
    } cases[] = {
        { "QQ==", { 0x41 }, 1 },
        { "QUI=", { 0x41, 0x42 }, 2 },
        { "QUJD", { 0x41, 0x42, 0x43 }, 3 },
        { "QQ=B", { 0x41, 0x01 }, 2 },
        { "QUJDQQ=BQUJD",
          { 0x41, 0x42, 0x43, 0x41, 0x01, 0x41, 0x42, 0x43 },
          8 },
        { "QQ==QUJD", { 0x41, 0x41, 0x42, 0x43 }, 4 },
        { " Q\tU\nJ\rD ", { 0x41, 0x42, 0x43 }, 3 },
        { "QQ==\nQUJD", { 0x41, 0x41, 0x42, 0x43 }, 4 },
        { "QQ", { 0 }, 0 },
        { "QQ=", { 0 }, 0 },
        { "QUJ", { 0 }, 0 },
    };
    for (size_t ci = 0; ci < sizeof(cases) / sizeof(cases[0]); ci++) {
        const uint8_t *in = (const uint8_t *)cases[ci].in;
        size_t len = strlen(cases[ci].in);
        uint8_t out[32];
        size_t o = 0;
        ASSERT_TRUE(decode_chunks(in, len, 1, out, &o));
        ASSERT_EQ(o, cases[ci].n);
        ASSERT_TRUE(memcmp(out, cases[ci].want, o) == 0);

        CfrTerm *vt = make_term(24, 80);
        size_t dlen = 99;
        uint8_t *dec = cfr_base64_decode(vt, cases[ci].in, len, &dlen);
        ASSERT_NOT_NULL(dec);
        ASSERT_EQ(dlen, cases[ci].n);
        ASSERT_TRUE(memcmp(dec, cases[ci].want, dlen) == 0);
        cfr_dealloc(vt, dec);
        cfr_free(vt);
    }
}

static void test_base64_decoder_invalid(void)
{
    uint8_t out[32];
    size_t o = 0;
    static const char *bad[] = { "!AAA", "AA!A", "AAAA!AAA", "A===" };
    for (size_t bi = 0; bi < sizeof(bad) / sizeof(bad[0]); bi++) {
        ASSERT_FALSE(decode_chunks((const uint8_t *)bad[bi],
                                   strlen(bad[bi]), 2, out, &o));

        CfrTerm *vt = make_term(24, 80);
        size_t dlen = 99;
        uint8_t *dec = cfr_base64_decode(vt, bad[bi], strlen(bad[bi]), &dlen);
        ASSERT_NULL(dec);
        cfr_free(vt);
    }

    /* A failure is sticky and later input produces no output. */
    CfrBase64Dec st;
    cfr_base64_dec_init(&st);
    ASSERT_EQ(cfr_base64_dec_feed(&st, (const uint8_t *)"AA!A", 4, out), 0);
    ASSERT_TRUE(st.failed);
    ASSERT_EQ(cfr_base64_dec_feed(&st, (const uint8_t *)"QUJD", 4, out), 0);
    ASSERT_EQ(cfr_base64_dec_bound(&st, 100), 0);

    /* One to three trailing characters are ignored without error, even
     * when they are not base64 letters. */
    ASSERT_TRUE(decode_chunks((const uint8_t *)"AAAA!", 5, 1, out, &o));
    ASSERT_EQ(o, 3);
    ASSERT_EQ(out[0], 0);
    ASSERT_EQ(out[1], 0);
    ASSERT_EQ(out[2], 0);
}

static void test_base64_decoder_null_output_holds_input(void)
{
    CfrBase64Dec st;
    cfr_base64_dec_init(&st);
    uint8_t out[8];

    /* Two characters hold no output, so a NULL output buffer is legal and
     * the characters must stay pending for the next call. */
    ASSERT_EQ(cfr_base64_dec_feed(&st, (const uint8_t *)"QU", 2, NULL), 0);
    ASSERT_FALSE(st.failed);
    ASSERT_EQ(cfr_base64_dec_bound(&st, 2), 3);
    ASSERT_EQ(cfr_base64_dec_feed(&st, (const uint8_t *)"JD", 2, out), 3);
    ASSERT_FALSE(st.failed);
    ASSERT_EQ(out[0], 'A');
    ASSERT_EQ(out[1], 'B');
    ASSERT_EQ(out[2], 'C');

    /* A complete group with no output buffer has something to write, so
     * it fails rather than silently dropping the bytes. */
    cfr_base64_dec_init(&st);
    ASSERT_EQ(cfr_base64_dec_feed(&st, (const uint8_t *)"QUJD", 4, NULL), 0);
    ASSERT_TRUE(st.failed);
}

/* The decoded image does not depend on where the base64 text is split
 * across chunked messages: every two-way split position, and one
 * character at a time, must produce the same pixels. */
static void test_chunked_split_every_position(void)
{
    const int w = 3, h = 2;
    uint8_t rgba[3 * 2 * 4];
    for (int i = 0; i < w * h; i++) {
        rgba[i * 4 + 0] = (uint8_t)(i * 10 + 1);
        rgba[i * 4 + 1] = (uint8_t)(i * 20 + 2);
        rgba[i * 4 + 2] = (uint8_t)(i * 30 + 3);
        rgba[i * 4 + 3] = 255;
    }
    char b64[128];
    b64_encode(rgba, sizeof(rgba), b64);
    size_t b64_len = strlen(b64);

    CfrTerm *vt = make_term(24, 80);
    char seq[512];

    for (size_t at = 0; at <= b64_len; at++) {
        g_output_len = 0;
        g_output[0] = '\0';
        if (at > 0) {
            snprintf(seq, sizeof(seq),
                     "\x1b_Ga=t,f=32,s=%d,v=%d,i=11,m=1;%.*s\x1b\\",
                     w, h, (int)at, b64);
            feed(vt, seq);
        } else {
            snprintf(seq, sizeof(seq),
                     "\x1b_Ga=t,f=32,s=%d,v=%d,i=11,m=1\x1b\\", w, h);
            feed(vt, seq);
        }
        if (at < b64_len) {
            snprintf(seq, sizeof(seq), "\x1b_Gm=0;%s\x1b\\", b64 + at);
            feed(vt, seq);
        } else {
            feed(vt, "\x1b_Gm=0\x1b\\");
        }

        ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);
        int count = 0;
        const CfrImage *imgs = cfr_get_images(vt, &count);
        ASSERT_NOT_NULL(imgs);
        ASSERT_EQ(count, 1);
        ASSERT_EQ(imgs[0].width_px, w);
        ASSERT_EQ(imgs[0].height_px, h);
        ASSERT_EQ(memcmp(imgs[0].rgba, rgba, sizeof(rgba)), 0);
    }

    /* One character per chunk. */
    g_output_len = 0;
    g_output[0] = '\0';
    for (size_t i = 0; i < b64_len; i++) {
        if (i == 0)
            snprintf(seq, sizeof(seq),
                     "\x1b_Ga=t,f=32,s=%d,v=%d,i=11,m=1;%c\x1b\\",
                     w, h, b64[i]);
        else if (i + 1 < b64_len)
            snprintf(seq, sizeof(seq), "\x1b_Gm=1;%c\x1b\\", b64[i]);
        else
            snprintf(seq, sizeof(seq), "\x1b_Gm=0;%c\x1b\\", b64[i]);
        feed(vt, seq);
    }
    ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(memcmp(imgs[0].rgba, rgba, sizeof(rgba)), 0);
    cfr_free(vt);
}

/* Whitespace inside the payload is skipped wherever it falls, including
 * across chunk boundaries, and padding may appear in the middle of the
 * stream: a padded group decodes, then decoding continues. */
static void test_chunked_whitespace_and_mid_padding(void)
{
    const int w = 2, h = 2;
    uint8_t rgba[16];
    for (int i = 0; i < 16; i++)
        rgba[i] = (uint8_t)(0x40 + i);
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    size_t b64_len = strlen(b64);

    char spaced[160];
    size_t si = 0;
    for (size_t i = 0; i < b64_len; i++) {
        spaced[si++] = b64[i];
        if (i % 3 == 1)
            spaced[si++] = ' ';
    }
    spaced[si] = '\0';
    size_t spaced_len = si;

    CfrTerm *vt = make_term(24, 80);
    char seq[512];
    size_t cut1 = spaced_len / 3;
    size_t cut2 = (2 * spaced_len) / 3;
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=%d,v=%d,i=12,m=1;%.*s\x1b\\",
             w, h, (int)cut1, spaced);
    feed(vt, seq);
    snprintf(seq, sizeof(seq), "\x1b_Gm=1;%.*s\x1b\\",
             (int)(cut2 - cut1), spaced + cut1);
    feed(vt, seq);
    snprintf(seq, sizeof(seq), "\x1b_Gm=0;%s\x1b\\", spaced + cut2);
    feed(vt, seq);
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(memcmp(imgs[0].rgba, rgba, sizeof(rgba)), 0);
    cfr_free(vt);

    /* Padding in the middle: "QQ==" decodes 0x41, then the next group
     * decodes the remaining seven bytes. */
    uint8_t pixels[8] = { 0x41, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70 };
    char tail[32];
    b64_encode(pixels + 1, 7, tail);
    char mid[64];
    snprintf(mid, sizeof(mid), "QQ==%s", tail);
    size_t mid_len = strlen(mid);

    vt = make_term(24, 80);
    size_t half = mid_len / 2;
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=1,i=13,m=1;%.*s\x1b\\",
             (int)half, mid);
    feed(vt, seq);
    snprintf(seq, sizeof(seq), "\x1b_Gm=0;%s\x1b\\", mid + half);
    feed(vt, seq);
    count = 0;
    imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].width_px, 2);
    ASSERT_EQ(imgs[0].height_px, 1);
    ASSERT_EQ(memcmp(imgs[0].rgba, pixels, sizeof(pixels)), 0);
    cfr_free(vt);
}

/* An invalid character in the first, middle or last chunk fails the
 * upload, but the decode-failed reply waits for the last chunk. */
static void test_chunked_invalid_char_positions(void)
{
    const int w = 4, h = 4;
    uint8_t rgba[64];
    for (int i = 0; i < 64; i++)
        rgba[i] = (uint8_t)i;
    char b64[128];
    b64_encode(rgba, sizeof(rgba), b64);
    size_t len = strlen(b64);
    size_t third = len / 3;
    size_t starts[3] = { 0, third, 2 * third };
    size_t ends[3] = { third, 2 * third, len };

    for (int bad = 0; bad < 3; bad++) {
        char parts[3][64];
        for (int c = 0; c < 3; c++) {
            size_t n = ends[c] - starts[c];
            memcpy(parts[c], b64 + starts[c], n);
            parts[c][n] = '\0';
        }
        parts[bad][0] = '!';

        CfrTerm *vt = make_term(24, 80);
        char seq[512];
        g_output_len = 0;
        g_output[0] = '\0';
        snprintf(seq, sizeof(seq),
                 "\x1b_Ga=t,f=32,s=%d,v=%d,i=14,m=1;%s\x1b\\", w, h, parts[0]);
        feed(vt, seq);
        ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);
        snprintf(seq, sizeof(seq), "\x1b_Gm=1;%s\x1b\\", parts[1]);
        feed(vt, seq);
        ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);
        snprintf(seq, sizeof(seq), "\x1b_Gm=0;%s\x1b\\", parts[2]);
        feed(vt, seq);
        ASSERT_TRUE(strstr(g_output, "decode failed") != NULL);
        int count = 0;
        cfr_get_images(vt, &count);
        ASSERT_EQ(count, 0);
        cfr_free(vt);
    }
}

/* Payload length and stated dimensions that do not agree, or that are
 * zero, negative or huge, fail cleanly or keep the existing clipping. */
static void test_transmit_dimension_edges(void)
{
    uint8_t rgba[16];
    for (int i = 0; i < 16; i++)
        rgba[i] = (uint8_t)(i + 1);
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    char seq[512];

    /* Too little data for the stated 2x2 image. */
    CfrTerm *vt = make_term(24, 80);
    uint8_t one[4] = { 9, 8, 7, 6 };
    char one64[16];
    b64_encode(one, sizeof(one), one64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=1;%s\x1b\\", one64);
    feed(vt, seq);
    ASSERT_TRUE(strstr(g_output, "decode failed") != NULL);
    int count = 0;
    cfr_get_images(vt, &count);
    ASSERT_EQ(count, 0);
    cfr_free(vt);

    /* Too much data: the first width*height*4 bytes are the image. */
    vt = make_term(24, 80);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);
    ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);
    count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].width_px, 1);
    ASSERT_EQ(imgs[0].height_px, 1);
    ASSERT_EQ(memcmp(imgs[0].rgba, rgba, 4), 0);
    cfr_free(vt);

    /* Zero width or height stores nothing. */
    static const char *const zero_dims[] = { "s=0,v=1", "s=1,v=0" };
    for (size_t i = 0; i < 2; i++) {
        vt = make_term(24, 80);
        snprintf(seq, sizeof(seq),
                 "\x1b_Ga=t,f=32,%s,i=1;%s\x1b\\", zero_dims[i], b64);
        feed(vt, seq);
        count = 0;
        cfr_get_images(vt, &count);
        ASSERT_EQ(count, 0);
        cfr_free(vt);
    }

    /* Negative or huge dimensions fail the decode. */
    static const char *const bad_dims[] = {
        "s=-1,v=1", "s=1,v=-1", "s=100000000,v=1", "s=10000,v=10000"
    };
    for (size_t i = 0; i < sizeof(bad_dims) / sizeof(bad_dims[0]); i++) {
        vt = make_term(24, 80);
        snprintf(seq, sizeof(seq),
                 "\x1b_Ga=t,f=32,%s,i=1;%s\x1b\\", bad_dims[i], b64);
        feed(vt, seq);
        ASSERT_TRUE(strstr(g_output, "decode failed") != NULL);
        count = 0;
        cfr_get_images(vt, &count);
        ASSERT_EQ(count, 0);
        cfr_free(vt);
    }
}

/* Deleting an upload in flight, or a terminal reset mid-upload, leaves
 * no state behind: the next upload completes on its own. */
static void test_upload_reset_after_abort(void)
{
    uint8_t first[16], second[16];
    for (int i = 0; i < 16; i++) {
        first[i] = (uint8_t)(i + 1);
        second[i] = (uint8_t)(200 - i);
    }
    char f64[64], s64[64], seq[512];
    b64_encode(first, sizeof(first), f64);
    b64_encode(second, sizeof(second), s64);
    size_t len = strlen(f64);
    size_t half = len / 2;

    /* Delete mid-upload. */
    CfrTerm *vt = make_term(24, 80);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=1,m=1;%.*s\x1b\\", (int)half, f64);
    feed(vt, seq);
    feed(vt, "\x1b_Ga=d,d=a\x1b\\");
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=2,m=1;%.*s\x1b\\", (int)half, s64);
    feed(vt, seq);
    snprintf(seq, sizeof(seq), "\x1b_Gm=0;%s\x1b\\", s64 + half);
    feed(vt, seq);
    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ((long long)imgs[0].id, 2);
    ASSERT_EQ(memcmp(imgs[0].rgba, second, sizeof(second)), 0);
    cfr_free(vt);

    /* RIS mid-upload. */
    vt = make_term(24, 80);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=1,m=1;%.*s\x1b\\", (int)half, f64);
    feed(vt, seq);
    feed(vt, "\033c");
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=3;%s\x1b\\", s64);
    feed(vt, seq);
    count = 0;
    imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ((long long)imgs[0].id, 3);
    ASSERT_EQ(memcmp(imgs[0].rgba, second, sizeof(second)), 0);
    cfr_free(vt);
}

/* A finished upload keeps a small decoded buffer for the next one;
 * terminal reset frees it. */
static void test_upload_buffer_retained_and_reset(void)
{
    CfrTerm *vt = make_term(24, 80);
    uint8_t rgb[6] = { 1, 2, 3, 4, 5, 6 };
    char b64[32];
    b64_encode(rgb, sizeof(rgb), b64);
    char seq[256];
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=24,s=2,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(imgs[0].rgba[0], 1);
    ASSERT_EQ(imgs[0].rgba[3], 255);
    ASSERT_EQ(imgs[0].rgba[4], 4);
    ASSERT_EQ(imgs[0].rgba[7], 255);

    ASSERT_NOT_NULL(vt->kchunk.data);
    ASSERT_TRUE(vt->kchunk.cap >= 6);
    ASSERT_EQ(vt->kchunk.len, 0);
    ASSERT_FALSE(vt->kchunk.active);
    ASSERT_NULL(vt->kchunk.ctrl);

    feed(vt, "\033c");
    ASSERT_NULL(vt->kchunk.data);
    ASSERT_EQ(vt->kchunk.cap, 0);
    cfr_free(vt);
}

/* A raw RGBA upload hands its decoded buffer to the store without a
 * copy; the upload state forgets it and the store accounts for its full
 * capacity until the image is deleted. */
static void test_upload_hands_over_buffer(void)
{
    CfrTerm *vt = make_term(24, 80);
    uint8_t rgba[16];
    for (int i = 0; i < 16; i++)
        rgba[i] = (uint8_t)(i + 1);
    char b64[64];
    b64_encode(rgba, sizeof(rgba), b64);
    size_t half = strlen(b64) / 2;

    char seq[512];
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=1,m=1;%.*s\x1b\\", (int)half, b64);
    feed(vt, seq);
    snprintf(seq, sizeof(seq), "\x1b_Gm=0;%s\x1b\\", b64 + half);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_NOT_NULL(imgs);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(memcmp(imgs[0].rgba, rgba, sizeof(rgba)), 0);

    /* The upload state handed the buffer over and forgot it. */
    ASSERT_NULL(vt->kchunk.data);
    ASSERT_EQ(vt->kchunk.cap, (size_t)0);
    ASSERT_NOT_NULL(vt->images);
    ASSERT_EQ(vt->images->live_bytes, vt->images->imgs[0].cap);
    ASSERT_TRUE(vt->images->live_bytes >= 16);

    cfr_img_clear_all(vt, vt->images);
    ASSERT_EQ(vt->images->live_bytes, (size_t)0);
    cfr_free(vt);
}

/* A buffer more than a quarter larger than the image is not handed
 * over: the image gets its own copy and the upload keeps the buffer. */
static void test_upload_large_buffer_copies(void)
{
    CfrTerm *vt = make_term(24, 80);

    /* Prime the upload state with a 256-byte retained buffer through a
     * format-24 upload (its buffer grows from 256). */
    uint8_t rgb[6] = { 1, 2, 3, 4, 5, 6 };
    char b64[64], seq[512];
    b64_encode(rgb, sizeof(rgb), b64);
    snprintf(seq, sizeof(seq), "\x1b_Ga=t,f=24,s=2,v=1,i=1;%s\x1b\\", b64);
    feed(vt, seq);
    ASSERT_NOT_NULL(vt->kchunk.data);
    size_t big_cap = vt->kchunk.cap;
    ASSERT_TRUE(big_cap > 16 + 16 / 4);

    uint8_t rgba[16];
    for (int i = 0; i < 16; i++)
        rgba[i] = (uint8_t)(0x80 + i);
    b64_encode(rgba, sizeof(rgba), b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=2;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 2);
    /* The upload state still holds its oversized buffer; the image got
     * its own copy. */
    ASSERT_NOT_NULL(vt->kchunk.data);
    ASSERT_EQ(vt->kchunk.cap, big_cap);
    int found = 0;
    for (int i = 0; i < count; i++) {
        if (imgs[i].id == 2) {
            ASSERT_EQ(memcmp(imgs[i].rgba, rgba, sizeof(rgba)), 0);
            found++;
        }
    }
    ASSERT_EQ(found, 1);
    cfr_free(vt);
}

/* Several images in a row, smaller and larger, replacing the same id. */
static void test_sequential_transmits_sizes_and_replace(void)
{
    CfrTerm *vt = make_term(24, 80);
    char seq[1024];

    uint8_t *red = make_rgba(2, 2, 255, 0, 0, 255);
    char b64[1024];
    b64_encode(red, 16, b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=2,v=2,i=5;%s\x1b\\", b64);
    feed(vt, seq);

    uint8_t *green = make_rgba(9, 7, 0, 255, 0, 255);
    b64_encode(green, 9 * 7 * 4, b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=9,v=7,i=6;%s\x1b\\", b64);
    feed(vt, seq);

    int count = 0;
    const CfrImage *imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 2);

    /* Same id, smaller. */
    uint8_t *blue = make_rgba(1, 1, 0, 0, 255, 255);
    b64_encode(blue, 4, b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=1,v=1,i=5;%s\x1b\\", b64);
    feed(vt, seq);
    count = 0;
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 2);
    int found = 0;
    for (int i = 0; i < count; i++) {
        if (imgs[i].id == 5) {
            ASSERT_EQ(imgs[i].width_px, 1);
            ASSERT_EQ(imgs[i].rgba[2], 255);
            found++;
        } else if (imgs[i].id == 6) {
            ASSERT_EQ(imgs[i].width_px, 9);
            ASSERT_EQ(imgs[i].rgba[1], 255);
            found++;
        }
    }
    ASSERT_EQ(found, 2);

    /* Same id again, larger. */
    uint8_t *white = make_rgba(5, 4, 255, 255, 255, 255);
    b64_encode(white, 5 * 4 * 4, b64);
    snprintf(seq, sizeof(seq),
             "\x1b_Ga=t,f=32,s=5,v=4,i=5;%s\x1b\\", b64);
    feed(vt, seq);
    count = 0;
    imgs = cfr_get_images(vt, &count);
    ASSERT_EQ(count, 2);
    for (int i = 0; i < count; i++) {
        if (imgs[i].id == 5) {
            ASSERT_EQ(imgs[i].width_px, 5);
            ASSERT_EQ(imgs[i].height_px, 4);
            ASSERT_EQ(imgs[i].rgba[0], 255);
            ASSERT_EQ(imgs[i].rgba[1], 255);
            ASSERT_EQ(imgs[i].rgba[2], 255);
        }
    }
    ASSERT_TRUE(strstr(g_output, "EINVAL") == NULL);

    free(red);
    free(green);
    free(blue);
    free(white);
    cfr_free(vt);
}

/* --------------------------------------------------------------- */
/* main                                                           */
/* --------------------------------------------------------------- */

int main(int argc, char *argv[])
{
    test_parse_args(argc, argv);
    printf("Running kitty graphics protocol tests:\n");

    RUN_TEST(test_apc_router_graphics);
    RUN_TEST(test_apc_router_lottie);
    RUN_TEST(test_base64_decoder_stream_and_split);
    RUN_TEST(test_base64_decoder_whitespace_and_padding);
    RUN_TEST(test_base64_decoder_invalid);
    RUN_TEST(test_base64_decoder_null_output_holds_input);
    RUN_TEST(test_query);
    RUN_TEST(test_query_capabilities);
    RUN_TEST(test_query_quiet);
    RUN_TEST(test_feature_queries);
    RUN_TEST(test_transmit_rgba);
    RUN_TEST(test_transmit_alpha);
    RUN_TEST(test_delete_all);
    RUN_TEST(test_delete_all_keeps_scrolled_placements);
    RUN_TEST(test_osc5555_carrier);
    RUN_TEST(test_transmit_client_id);
    RUN_TEST(test_transmit_image_number_assigns_id);
    RUN_TEST(test_image_number_names_the_newest);
    RUN_TEST(test_image_number_frame_replaces_newest);
    RUN_TEST(test_image_number_with_id_is_error);
    RUN_TEST(test_image_number_is_screen_scoped);
    RUN_TEST(test_place);
    RUN_TEST(test_place_cell_size_from_aspect);
    RUN_TEST(test_natural_size_placement_is_device_pixels);
    RUN_TEST(test_place_cursor_advance);
    RUN_TEST(test_place_virtual);
    RUN_TEST(test_place_relative);
    RUN_TEST(test_delete_by_id);
    RUN_TEST(test_delete_by_cell);
    RUN_TEST(test_delete_cursor_column_row);
    RUN_TEST(test_delete_by_z_index);
    RUN_TEST(test_delete_by_id_range);
    RUN_TEST(test_delete_by_number);
    RUN_TEST(test_delete_aborts_chunked_upload);
    RUN_TEST(test_delete_placement_reports_damage);
    RUN_TEST(test_outbound_carrier);
    RUN_TEST(test_chunked_transmit);
    RUN_TEST(test_chunked_transmit_no_action);
    RUN_TEST(test_chunked_transmit_control_only_first);
    RUN_TEST(test_chunked_transmit_capacity_boundary);
    RUN_TEST(test_chunked_split_every_position);
    RUN_TEST(test_chunked_whitespace_and_mid_padding);
    RUN_TEST(test_chunked_invalid_char_positions);
    RUN_TEST(test_upload_reset_after_abort);
    RUN_TEST(test_upload_buffer_retained_and_reset);
    RUN_TEST(test_upload_hands_over_buffer);
    RUN_TEST(test_upload_large_buffer_copies);
    RUN_TEST(test_sequential_transmits_sizes_and_replace);
    RUN_TEST(test_transmit_dimension_edges);
    RUN_TEST(test_chunked_upload_is_per_terminal);
    RUN_TEST(test_animate_put_frame);
    RUN_TEST(test_zlib_transmit);
    RUN_TEST(test_compose_accepted);
    RUN_TEST(test_transmit_and_place);
    RUN_TEST(test_transmit_and_place_cursor_advance);
    RUN_TEST(test_transmit_chunked_keeps_display_size);
    RUN_TEST(test_transmit_no_cursor_move);
    RUN_TEST(test_chunked_transmit_no_cursor_move);
    RUN_TEST(test_transmit_full_width_no_extra_scroll);
    RUN_TEST(test_transmit_taller_than_screen_no_spin);
    RUN_TEST(test_transmit_no_id_creates_new_image);
    RUN_TEST(test_retransmit_id_drops_placements);
    RUN_TEST(test_retransmit_id_bumps_version);
    RUN_TEST(test_frame_keeps_placements);
    RUN_TEST(test_frame_rect_composes_onto_base);
    RUN_TEST(test_animate_playback_clock);
    RUN_TEST(test_animate_stop_loading_gapless);
    RUN_TEST(test_delete_frames);
    RUN_TEST(test_clear_on_ed_kitty_only);
    RUN_TEST(test_scroll_culls_kitty_only);
    RUN_TEST(test_png_transmit_without_dimensions);
    RUN_TEST(test_png_chunked_without_dimensions);
    RUN_TEST(test_raw_transmit_still_needs_dimensions);
    RUN_TEST(test_unplaced_image_survives_ed2);
    RUN_TEST(test_erase_does_not_touch_kitty);
    RUN_TEST(test_ed2_clears_the_visible_kitty_image);
    RUN_TEST(test_ed2_clears_the_kitty_image_that_scrolled_up);
    RUN_TEST(test_delete_all_is_kitty_only);
    RUN_TEST(test_delete_by_id_is_kitty_scoped);
    RUN_TEST(test_placement_reports_damage);
    RUN_TEST(test_content_damage_is_not_image_damage);
    RUN_TEST(test_altscreen_images_are_per_screen);
    RUN_TEST(test_altscreen_delete_is_screen_scoped);

    TEST_SUMMARY();
}
